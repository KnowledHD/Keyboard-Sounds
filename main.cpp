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
    //  Estado
    // ---------------------------------------------------------------
    // Modo Individual: key1.wav, key2.wav, ... (sin limite) + space/enter/backspace opcionales
    std::vector<FMOD::Sound*> g_keySounds;
    FMOD::Sound* g_space = nullptr;
    FMOD::Sound* g_enter = nullptr;
    FMOD::Sound* g_backspace = nullptr;
    bool g_individualLoaded = false;

    // Modo Key: keyboard.wav + config.json (nombre de tecla -> tramos de audio)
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
    //  Modo Individual: archivos sueltos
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

        // key1.wav, key2.wav, key3.wav... hasta que falte uno
        for (int i = 1; i <= 999; i++) {
            auto s = loadFile(fmt::format("key{}.wav", i).c_str());
            if (!s) break;
            g_keySounds.push_back(s);
        }
        g_space = loadFile("space.wav");
        g_enter = loadFile("enter.wav");
        g_backspace = loadFile("backspace.wav");
        log::info("Modo Individual: {} sonidos de tecla cargados", g_keySounds.size());
    }

    FMOD::Sound* randomIndividualSound() {
        ensureIndividualLoaded();
        if (g_keySounds.empty()) return nullptr;
        std::uniform_int_distribution<size_t> dist(0, g_keySounds.size() - 1);
        return g_keySounds[dist(rng())];
    }

    // ---------------------------------------------------------------
    //  Modo Keypack: un audio largo + JSON con los tramos de cada tecla
    // ---------------------------------------------------------------
    struct Range { double startMs; double endMs; };

    // Busca recursivamente objetos que tengan "timing": { "Tab": { "timing": [[ini, fin]] } }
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
            log::warn("Modo Keypack: no se pudo leer config.json");
            return;
        }
        auto wavRes = utils::file::readBinary(dir / "keyboard.wav");
        if (!wavRes) {
            log::warn("Modo Keypack: no se pudo leer keyboard.wav");
            return;
        }

        auto bytes = std::move(wavRes.unwrap());
        WavPcm wav;
        if (!parseWav(bytes, wav)) {
            log::warn("Modo Keypack: keyboard.wav debe ser un WAV PCM de 16 bits");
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
        log::info("Modo Keypack: {} teclas del JSON, {} sonidos cargados", g_pack.size(), sounds);
    }

    FMOD::Sound* randomPackSound() {
        ensurePackLoaded();
        if (g_pack.empty()) return nullptr;
        auto it = g_pack.begin();
        std::advance(it, std::uniform_int_distribution<size_t>(0, g_pack.size() - 1)(rng()));
        auto& list = it->second;
        return list[std::uniform_int_distribution<size_t>(0, list.size() - 1)(rng())];
    }

    // Nombres con los que puede aparecer una tecla en el JSON (los codigos son los de Windows)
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
        return nullptr; // tecla que no esta en el JSON: no suena
    }

    // ---------------------------------------------------------------
    //  Reproduccion
    // ---------------------------------------------------------------
    // volume: de 1 a 100
    void playSoundAtVolume(FMOD::Sound* sound, int64_t volume) {
        if (!sound) return;

        auto system = fmodSystem();
        if (!system) return;

        // Sin grupo de canales del juego => no le afecta el volumen de Musica ni SFX
        FMOD::Channel* channel = nullptr;
        FMOD_RESULT result = system->playSound(sound, nullptr, true, &channel);
        if (result != FMOD_OK || !channel) {
            log::warn("playSound fallo (FMOD error {})", static_cast<int>(result));
            return;
        }

        float vol = static_cast<float>(std::clamp<int64_t>(volume, 1, 100)) / 100.f;
        channel->setVolume(vol);
        channel->setPaused(false);
    }

    void playSound(FMOD::Sound* sound) {
        auto mod = Mod::get();
        if (!mod->getSettingValue<bool>("enabled")) return;
        playSoundAtVolume(sound, mod->getSettingValue<int64_t>("volume"));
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
//  MODO INDIVIDUAL: letras, numeros y espacio llegan por el callback de caracteres
// ---------------------------------------------------------------
class $modify(KeySoundView, CCEGLView) {
    void onGLFWCharCallback(GLFWwindow* window, unsigned int c) {
        CCEGLView::onGLFWCharCallback(window, c);

        if (isKeypackMode()) return;
        if ((c < 32 && c != 13) || c == 127) return;
        if (!textFieldActive()) return;

        logFirst("Individual: caracter escrito en caja de texto");
        ensureIndividualLoaded();
        if (c == 32 && g_space) playSound(g_space);
        else if (c == 13 && g_enter) playSound(g_enter);
        else playSound(randomIndividualSound());
    }
};

// MODO INDIVIDUAL: borrar con Backspace
class $modify(KeySoundIME, CCIMEDispatcher) {
    void dispatchDeleteBackward() {
        CCIMEDispatcher::dispatchDeleteBackward();

        if (isKeypackMode()) return;

        logFirst("Individual: backspace en caja de texto");
        ensureIndividualLoaded();
        playSound(g_backspace ? g_backspace : randomIndividualSound());
    }
};

// ---------------------------------------------------------------
//  MODO CONJUNTO: cada tecla suena segun el tramo de keyboard.wav indicado en config.json
// ---------------------------------------------------------------
class $modify(KeySoundKeyboard, CCKeyboardDispatcher) {
    bool dispatchKeyboardMSG(enumKeyCodes key, bool down, bool repeat, double timestamp) {
        // Se mira antes de enviar la tecla, porque Enter puede cerrar la caja de texto
        bool active = down && isKeypackMode() && textFieldActive();

        bool result = CCKeyboardDispatcher::dispatchKeyboardMSG(key, down, repeat, timestamp);

        if (active) {
            logFirst("Keypack: tecla pulsada en caja de texto");
            playSound(packSoundForKey(static_cast<int>(key)));
        }
        return result;
    }
};

// ---------------------------------------------------------------
//  Al mover el slider del volumen (antes de pulsar Apply), suena una tecla al azar
// ---------------------------------------------------------------
$execute {
    log::info("Keyboard Sounds v6 iniciado: modo Individual y modo Keypack");

    SettingNodeValueChangeEventV3(Mod::get(), "volume").listen(
        [](SettingNodeV3* node, bool isCommit) {
            int64_t committed = Mod::get()->getSettingValue<int64_t>("volume");
            int64_t value = committed;
            if (auto intNode = typeinfo_cast<SettingValueNodeV3<IntSettingV3>*>(node)) {
                value = intNode->getValue(); // valor sin confirmar
            }

            // Al abrir los ajustes el valor es el mismo que el guardado: no suena nada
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
