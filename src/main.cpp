#include <Geode/Geode.hpp>
#include <Geode/cocos/text_input_node/CCIMEDispatcher.h>
#include <Geode/modify/CCEGLView.hpp>
#include <Geode/modify/CCIMEDispatcher.hpp>
#include <Geode/modify/CCKeyboardDispatcher.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>
#include <unordered_map>
#include <vector>

using namespace geode::prelude;

namespace {
    // ---------------------------------------------------------------
    //  State
    // ---------------------------------------------------------------
    // Individual mode: key1.wav, key2.wav, ... (no limit) + optional space/enter/backspace
    std::vector<FMOD::Sound*> g_keySounds;
    FMOD::Sound* g_space = nullptr;
    FMOD::Sound* g_enter = nullptr;
    FMOD::Sound* g_backspace = nullptr;
    bool g_individualLoaded = false;

    // Keypack mode: keyboard.wav + config.json (key name -> audio segments)
    std::unordered_map<std::string, std::vector<FMOD::Sound*>> g_pack;
    bool g_packLoaded = false;

    std::mt19937& rng() {
        static std::mt19937 gen{std::random_device{}()};
        return gen;
    }

    bool isKeypackMode() {
        return Mod::get()->getSettingValue<std::string>("mode") == "Keypack";
    }

    FMOD::System* fmodSystem() {
        auto engine = FMODAudioEngine::get();
        return engine ? engine->m_system : nullptr;
    }

    // ---------------------------------------------------------------
    //  Individual mode: separate files
    // ---------------------------------------------------------------
    FMOD::Sound* loadFile(char const* name) {
        auto system = fmodSystem();
        if (!system) return nullptr;

        std::string path = (Mod::get()->getResourcesDir() / name).string();
        FMOD::Sound* sound = nullptr;
        FMOD_RESULT result = system->createSound(
            path.c_str(), FMOD_DEFAULT | FMOD_CREATESAMPLE, nullptr, &sound
        );
        return result == FMOD_OK ? sound : nullptr;
    }

    void ensureIndividualLoaded() {
        if (g_individualLoaded) return;
        g_individualLoaded = true;

        // key1.wav, key2.wav, key3.wav... until one is missing
        for (int i = 1; i <= 999; i++) {
            auto s = loadFile(fmt::format("key{}.wav", i).c_str());
            if (!s) break;
            g_keySounds.push_back(s);
        }
        g_space = loadFile("space.wav");
        g_enter = loadFile("enter.wav");
        g_backspace = loadFile("backspace.wav");
        log::info("Individual mode: {} key sounds loaded", g_keySounds.size());
    }

    FMOD::Sound* randomIndividualSound() {
        ensureIndividualLoaded();
        if (g_keySounds.empty()) return nullptr;
        std::uniform_int_distribution<size_t> dist(0, g_keySounds.size() - 1);
        return g_keySounds[dist(rng())];
    }

    // ---------------------------------------------------------------
    //  Keypack mode: one long audio file + JSON with the segment of each key
    // ---------------------------------------------------------------
    struct Range { double startMs; double endMs; };

    // Recursively finds objects that have "timing": { "Tab": { "timing": [[start, end]] } }
    void scanJson(matjson::Value const& value, std::unordered_map<std::string, std::vector<Range>>& out) {
        if (!value.isObject()) return;
        for (auto const& [name, child] : value) {
            if (!child.isObject()) continue;

            bool foundTiming = false;
            for (auto const& [innerKey, inner] : child) {
                if (innerKey != "timing") continue;
                foundTiming = true;
                auto parsed = inner.as<std::vector<std::vector<double>>>();
                if (!parsed) continue;
                for (auto const& t : parsed.unwrap()) {
                    if (t.size() >= 2 && t[1] > t[0]) {
                        out[name].push_back({t[0], t[1]});
                    }
                }
            }
            if (!foundTiming) scanJson(child, out);
        }
    }

    struct WavPcm {
        uint16_t channels = 0;
        uint32_t sampleRate = 0;
        uint16_t bits = 0;
        uint8_t const* data = nullptr;
        size_t size = 0;
    };

    bool parseWav(std::vector<uint8_t> const& bytes, WavPcm& wav) {
        if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
            std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) return false;

        size_t pos = 12;
        uint16_t format = 0;
        while (pos + 8 <= bytes.size()) {
            uint32_t chunkSize = 0;
            std::memcpy(&chunkSize, bytes.data() + pos + 4, 4);
            auto body = bytes.data() + pos + 8;

            if (std::memcmp(bytes.data() + pos, "fmt ", 4) == 0 && pos + 8 + 16 <= bytes.size()) {
                std::memcpy(&format, body, 2);
                std::memcpy(&wav.channels, body + 2, 2);
                std::memcpy(&wav.sampleRate, body + 4, 4);
                std::memcpy(&wav.bits, body + 14, 2);
            } else if (std::memcmp(bytes.data() + pos, "data", 4) == 0) {
                wav.data = body;
                wav.size = std::min<size_t>(chunkSize, bytes.size() - (pos + 8));
                break;
            }
            pos += 8 + chunkSize + (chunkSize & 1);
        }
        return format == 1 && wav.bits == 16 && wav.channels > 0 && wav.data;
    }

    FMOD::Sound* createPcmSound(WavPcm const& wav, double startMs, double endMs) {
        auto system = fmodSystem();
        if (!system) return nullptr;

        size_t frameSize = wav.channels * 2;
        size_t totalFrames = wav.size / frameSize;
        size_t startFrame = std::min<size_t>(totalFrames, static_cast<size_t>(startMs * wav.sampleRate / 1000.0));
        size_t endFrame = std::min<size_t>(totalFrames, static_cast<size_t>(endMs * wav.sampleRate / 1000.0));
        if (endFrame <= startFrame) return nullptr;

        FMOD_CREATESOUNDEXINFO info;
        std::memset(&info, 0, sizeof(info));
        info.cbsize = sizeof(info);
        info.length = static_cast<unsigned int>((endFrame - startFrame) * frameSize);
        info.numchannels = wav.channels;
        info.defaultfrequency = static_cast<int>(wav.sampleRate);
        info.format = FMOD_SOUND_FORMAT_PCM16;

        FMOD::Sound* sound = nullptr;
        FMOD_RESULT result = system->createSound(
            reinterpret_cast<char const*>(wav.data + startFrame * frameSize),
            FMOD_OPENRAW | FMOD_OPENMEMORY | FMOD_CREATESAMPLE | FMOD_LOOP_OFF,
            &info, &sound
        );
        return result == FMOD_OK ? sound : nullptr;
    }

    void ensurePackLoaded() {
        if (g_packLoaded) return;
        g_packLoaded = true;

        auto dir = Mod::get()->getResourcesDir();

        auto jsonRes = utils::file::readJson(dir / "config.json");
        if (!jsonRes) {
            log::warn("Keypack mode: could not read config.json");
            return;
        }
        auto wavRes = utils::file::readBinary(dir / "keyboard.wav");
        if (!wavRes) {
            log::warn("Keypack mode: could not read keyboard.wav");
            return;
        }

        auto bytes = std::move(wavRes.unwrap());
        WavPcm wav;
        if (!parseWav(bytes, wav)) {
            log::warn("Keypack mode: keyboard.wav must be a 16-bit PCM WAV");
            return;
        }

        std::unordered_map<std::string, std::vector<Range>> ranges;
        scanJson(jsonRes.unwrap(), ranges);

        size_t sounds = 0;
        for (auto const& [name, list] : ranges) {
            for (auto const& r : list) {
                if (auto s = createPcmSound(wav, r.startMs, r.endMs)) {
                    g_pack[name].push_back(s);
                    sounds++;
                }
            }
        }
        log::info("Keypack mode: {} keys from the JSON, {} sounds loaded", g_pack.size(), sounds);
    }

    FMOD::Sound* randomPackSound() {
        ensurePackLoaded();
        if (g_pack.empty()) return nullptr;
        auto it = g_pack.begin();
        std::advance(it, std::uniform_int_distribution<size_t>(0, g_pack.size() - 1)(rng()));
        auto& list = it->second;
        return list[std::uniform_int_distribution<size_t>(0, list.size() - 1)(rng())];
    }
    // Names a key can have in the JSON (key codes are the Windows ones)
    std::vector<std::string> keyNames(int vk) {
        if (vk >= 0x41 && vk <= 0x5A) {
            std::string c(1, static_cast<char>(vk));
            return {"Key" + c, c};
        }
        if (vk >= 0x30 && vk <= 0x39) {
            std::string c(1, static_cast<char>(vk));
            return {"Digit" + c, c};
        }
        if (vk >= 0x70 && vk <= 0x7B) {
            return {"F" + std::to_string(vk - 0x70 + 1)};
        }
        if (vk >= 0x60 && vk <= 0x69) {
            return {"Numpad" + std::to_string(vk - 0x60)};
        }
        switch (vk) {
            case 0x08: return {"Backspace"};
            case 0x09: return {"Tab"};
            case 0x0D: return {"Enter"};
            case 0x10: return {"ShiftLeft", "ShiftRight", "Shift"};
            case 0xA0: return {"ShiftLeft", "Shift"};
            case 0xA1: return {"ShiftRight", "Shift"};
            case 0x11: return {"ControlLeft", "ControlRight", "Control"};
            case 0xA2: return {"ControlLeft", "Control"};
            case 0xA3: return {"ControlRight", "Control"};
            case 0x12: return {"AltLeft", "AltRight", "Alt"};
            case 0xA4: return {"AltLeft", "Alt"};
            case 0xA5: return {"AltRight", "Alt"};
            case 0x13: return {"Pause"};
            case 0x14: return {"CapsLock"};
            case 0x1B: return {"Escape"};
            case 0x20: return {"Space"};
            case 0x21: return {"PageUp"};
            case 0x22: return {"PageDown"};
            case 0x23: return {"End"};
            case 0x24: return {"Home"};
            case 0x25: return {"ArrowLeft", "Left"};
            case 0x26: return {"ArrowUp", "Up"};
            case 0x27: return {"ArrowRight", "Right"};
            case 0x28: return {"ArrowDown", "Down"};
            case 0x2C: return {"PrintScreen"};
            case 0x2D: return {"Insert"};
            case 0x2E: return {"Delete"};
            case 0x6A: return {"NumpadMultiply"};
            case 0x6B: return {"NumpadAdd"};
            case 0x6D: return {"NumpadSubtract"};
            case 0x6E: return {"NumpadDecimal"};
            case 0x6F: return {"NumpadDivide"};
            case 0x90: return {"NumLock"};
            case 0x91: return {"ScrollLock"};
            case 0xBA: return {"Semicolon"};
            case 0xBB: return {"Equal"};
            case 0xBC: return {"Comma"};
            case 0xBD: return {"Minus"};
            case 0xBE: return {"Period"};
            case 0xBF: return {"Slash"};
            case 0xC0: return {"Backquote"};
            case 0xDB: return {"BracketLeft"};
            case 0xDC: return {"Backslash"};
            case 0xDD: return {"BracketRight"};
            case 0xDE: return {"Quote"};
            default: return {};
        }
    }

    FMOD::Sound* packSoundForKey(int vk) {
        ensurePackLoaded();
        for (auto const& name : keyNames(vk)) {
            auto it = g_pack.find(name);
            if (it != g_pack.end() && !it->second.empty()) {
                auto& list = it->second;
                return list[std::uniform_int_distribution<size_t>(0, list.size() - 1)(rng())];
            }
        }
        return nullptr; // key not in the JSON: no sound
    }

    FMOD::Sound* packSoundByName(std::string const& name) {
        ensurePackLoaded();
        auto it = g_pack.find(name);
        if (it == g_pack.end() || it->second.empty()) return nullptr;
        auto& list = it->second;
        return list[std::uniform_int_distribution<size_t>(0, list.size() - 1)(rng())];
    }

    // Typed character -> key name in the JSON (Shift symbols use their base key)
    std::string charKeyName(unsigned int c) {
        if (c >= 'a' && c <= 'z') return std::string("Key") + static_cast<char>(c - 32);
        if (c >= 'A' && c <= 'Z') return std::string("Key") + static_cast<char>(c);
        if (c >= '0' && c <= '9') return std::string("Digit") + static_cast<char>(c);
        switch (c) {
            case ' ': return "Space";
            case ',': case '<': return "Comma";
            case '.': case '>': return "Period";
            case '/': case '?': return "Slash";
            case ';': case ':': return "Semicolon";
            case '\'': case '"': return "Quote";
            case '[': case '{': return "BracketLeft";
            case ']': case '}': return "BracketRight";
            case '\\': case '|': return "Backslash";
            case '-': case '_': return "Minus";
            case '=': case '+': return "Equal";
            case '`': case '~': return "Backquote";
            case '!': return "Digit1";
            case '@': return "Digit2";
            case '#': return "Digit3";
            case '$': return "Digit4";
            case '%': return "Digit5";
            case '^': return "Digit6";
            case '&': return "Digit7";
            case '*': return "Digit8";
            case '(': return "Digit9";
            case ')': return "Digit0";
            default: return "";
        }
    }

    // ---------------------------------------------------------------
    //  Playback
    // ---------------------------------------------------------------
    // volume: 1 to 100
    void playSoundAtVolume(FMOD::Sound* sound, int64_t volume) {
        if (!sound) return;

        auto system = fmodSystem();
        if (!system) return;

        // No game channel group => the game's Music and SFX volume don't affect it
        FMOD::Channel* channel = nullptr;
        FMOD_RESULT result = system->playSound(sound, nullptr, true, &channel);
        if (result != FMOD_OK || !channel) {
            log::warn("playSound failed (FMOD error {})", static_cast<int>(result));
            return;
        }

        float vol = static_cast<float>(std::clamp<int64_t>(volume, 1, 100)) / 100.f;
        channel->setVolume(vol);
        channel->setPaused(false);
    }

    void playSound(FMOD::Sound* sound) {
        auto mod = Mod::get();
        if (!mod->getSettingValue<bool>("enabled")) return;
        if (mod->getSettingValue<bool>("disable-ingame") && PlayLayer::get()) return;
        playSoundAtVolume(sound, mod->getSettingValue<int64_t>("volume"));
    }

    // Keypack mode: avoids one key press sounding twice (two input paths)
    void playPackSound(FMOD::Sound* sound) {
        if (!sound) return;
        using clock = std::chrono::steady_clock;
        static clock::time_point last{};
        auto now = clock::now();
        if (now - last < std::chrono::milliseconds(20)) return;
        last = now;
        playSound(sound);
    }

    bool outsideTextEnabled() {
        return Mod::get()->getSettingValue<bool>("outside-text");
    }

    bool textFieldActive() {
        auto ime = CCIMEDispatcher::sharedDispatcher();
        return ime && ime->hasDelegate();
    }

    int g_logCount = 0;
    void logFirst(char const* what) {
        if (g_logCount < 3) {
            g_logCount++;
            log::info("{}", what);
        }
    }
}
// ---------------------------------------------------------------
//  Characters typed in a text box
//  (with an active box, letters and numbers arrive here, not through the keyboard)
// ---------------------------------------------------------------
class $modify(KeySoundView, CCEGLView) {
    void onGLFWCharCallback(GLFWwindow* window, unsigned int c) {
        CCEGLView::onGLFWCharCallback(window, c);

        if (!textFieldActive()) return; // outside a box, the keyboard hook handles it

        if (isKeypackMode()) {
            if (c < 32 || c == 127) return; // Enter, Escape, etc. are handled by the keyboard hook
            logFirst("Keypack: character typed in text box");
            auto name = charKeyName(c);
            playPackSound(name.empty() ? randomPackSound() : packSoundByName(name));
            return;
        }

        if ((c < 32 && c != 13) || c == 127) return;
        logFirst("Individual: character typed in text box");
        ensureIndividualLoaded();
        if (c == 32 && g_space) playSound(g_space);
        else if (c == 13 && g_enter) playSound(g_enter);
        else playSound(randomIndividualSound());
    }
};

// Backspace inside a text box
class $modify(KeySoundIME, CCIMEDispatcher) {
    void dispatchDeleteBackward() {
        CCIMEDispatcher::dispatchDeleteBackward();

        if (isKeypackMode()) {
            logFirst("Keypack: backspace in text box");
            playPackSound(packSoundByName("Backspace"));
            return;
        }

        logFirst("Individual: backspace in text box");
        ensureIndividualLoaded();
        playSound(g_backspace ? g_backspace : randomIndividualSound());
    }
};

// ---------------------------------------------------------------
//  Keyboard: special keys inside text boxes (Enter, Escape...)
//  and any key outside them if the option is enabled
// ---------------------------------------------------------------
class $modify(KeySoundKeyboard, CCKeyboardDispatcher) {
    bool dispatchKeyboardMSG(enumKeyCodes key, bool down, bool repeat, double timestamp) {
        // Checked before sending the key, because Enter can close the text box
        bool inField = textFieldActive();

        bool result = CCKeyboardDispatcher::dispatchKeyboardMSG(key, down, repeat, timestamp);
        if (!down) return result;

        int vk = static_cast<int>(key);
        bool outside = outsideTextEnabled();

        if (isKeypackMode()) {
            if (inField || (outside && !repeat)) {
                logFirst("Keypack: key pressed");
                playPackSound(packSoundForKey(vk));
            }
        } else if (!inField && outside && !repeat) {
            // Individual mode outside a box: modifier keys make no sound
            bool modifier = vk == 0x10 || vk == 0x11 || vk == 0x12 || (vk >= 0xA0 && vk <= 0xA5);
            if (!modifier) {
                logFirst("Individual: key pressed outside a text box");
                ensureIndividualLoaded();
                FMOD::Sound* sound = nullptr;
                if (vk == 0x20 && g_space) sound = g_space;
                else if (vk == 0x0D && g_enter) sound = g_enter;
                else if (vk == 0x08 && g_backspace) sound = g_backspace;
                else sound = randomIndividualSound();
                playSound(sound);
            }
        }
        return result;
    }
};

// ---------------------------------------------------------------
//  Moving the volume slider (before pressing Apply) plays a random key sound
// ---------------------------------------------------------------
$execute {
    log::info("Keyboard Sounds v8 started: Individual and Keypack modes");

    SettingNodeValueChangeEventV3(Mod::get(), "volume").listen(
        [](SettingNodeV3* node, bool isCommit) {
            int64_t committed = Mod::get()->getSettingValue<int64_t>("volume");
            int64_t value = committed;
            if (auto intNode = typeinfo_cast<SettingValueNodeV3<IntSettingV3>*>(node)) {
                value = intNode->getValue(); // unconfirmed value
            }

            // When the settings open, the value equals the saved one: no sound
            if (value == committed) return;

            using clock = std::chrono::steady_clock;
            static clock::time_point last{};
            auto now = clock::now();
            if (now - last < std::chrono::milliseconds(80)) return;
            last = now;

            playSoundAtVolume(isKeypackMode() ? randomPackSound() : randomIndividualSound(), value);
        }
    ).leak();
};