// =====================================================================
//  Chest Glow - an SKSE plugin for Skyrim
//
//  What it does, in plain words:
//    1. Whenever a chest appears in the world, look inside it.
//    2. Sort each weapon into a tier by its gold value:
//         Legendary (yellow), Epic (purple) or Common (green).
//       The chest glows in the color of the best tier inside it.
//    3. Whenever items move in or out of a chest, look again, so the
//       glow goes away once you take the weapon.
//
//  Settings live in ChestGlow.ini. If SKSE Menu Framework is installed,
//  they can also be changed in-game from its menu.
// =====================================================================

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cctype>
#include <cstdarg>
#include <fstream>
#include <initializer_list>
#include <map>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    constexpr auto INI_PATH = "Data/SKSE/Plugins/ChestGlow.ini";

    // ---------------------------------------------------------------
    //  A tiny log file: Data/SKSE/Plugins/ChestGlow.log
    //  (With Mod Organizer 2 it lands in the "overwrite" folder.)
    // ---------------------------------------------------------------
    void Log(const std::string& a_text)
    {
        static std::mutex    lock;
        static std::ofstream file("Data/SKSE/Plugins/ChestGlow.log", std::ios::trunc);
        std::scoped_lock     guard(lock);
        if (file) {
            file << a_text << std::endl;
        }
    }

    // ---------------------------------------------------------------
    //  Settings (defaults here; ChestGlow.ini and the menu change them)
    // ---------------------------------------------------------------
    // One rarity tier: a gold range ("from" and "to", both included) and a color.
    struct Tier
    {
        const char* name;     // shown in the menu and log
        const char* iniName;  // used for the keys in ChestGlow.ini
        bool        enabled;
        int         from;
        int         to;
        bool        mustBeEnchanted;
        RE::Color   color;
    };

    // Best tier first. If ranges overlap, the better tier wins.
    constexpr int TIER_COUNT = 3;

    struct Settings
    {
        bool enabled = true;

        Tier tiers[TIER_COUNT] = {
            { "Legendary", "Legendary", true, 1000, 10000, false, RE::Color(255, 200, 0, 255) },  // yellow
            { "Epic", "Epic", true, 100, 1000, false, RE::Color(170, 60, 255, 255) },             // purple
            { "Common", "Common", true, 0, 100, false, RE::Color(60, 220, 80, 255) },             // green
        };
        bool artifactsAreLegendary = true;  // Daedric artifacts always count as Legendary
        std::string ignoreWeapons = "Wooden Sword, Fishing Rod";  // names (or parts of names) that never count

        bool  seamLight = true;           // the glowing seam line with rays or curtains
        bool  wholeGlow = false;          // the whole container glows (can be on together with the seam)
        float seamGlowStrength = 0.5f;    // how bright the seam glow and rays are
        bool  seamPulse = true;           // fade the seam glow up and down
        float pulseTime = 6.0f;           // seconds to fade from off to full (and back)
        bool  raysDance = true;           // rays sway and stretch on their own
        bool  auroraRays = true;          // soft aurora curtains instead of separate rays
        bool  auroraAccent = false;       // a second, higher aurora layer in a shifted color
        float accentHeight = 0.0f;        // raise or lower the accent layer (game units)
        float accentSize = 1.0f;          // make the accent layer taller or shorter
        float danceSpeed = 1.0f;          // how fast the rays move
        float danceAmount = 1.5f;         // how far the rays move
        bool  lightSurroundings = true;   // also shine real light onto the floor and walls
        float lightRadius = 100.0f;       // how far that light reaches (game units)
        float lightBrightness = 2.0f;     // how bright that light is
        float lightHeight = 0.0f;         // raise the light (toward the walls) or lower it (toward the floor)
        bool  lightPulse = true;          // the light fades with the glow's pulse
        bool  floorGlow = false;          // a soft pool of light painted on the floor (floor only)
        float floorGlowSize = 1.6f;       // pool size compared to the container
        float floorGlowStrength = 0.6f;   // pool brightness
        float seamHeight = 0.78f;       // where the seam is, as a share of the chest's height (0 = bottom, 1 = top)

        float     glowStrength = 1.0f;                  // 0.0 (faint) to 1.0 (strong)
        float     pulseSpeed = 1.0f;                    // how fast the glow breathes; 0 = steady
        bool      wholePulse = true;                    // whole-chest glow pulses (off = steady)

        bool showConsoleMessages = false;  // print to the ~ console when a chest glows
        bool detailedLog = false;          // write every chest check to ChestGlow.log

        float scanRadius = 3000.0f;  // how far around you to look for containers (game units)
        float scanInterval = 2.0f;   // seconds between looks

        std::string glowTexture;  // optional: a texture path to use instead of the automatic pick

        bool autoDetectSeam = true;  // find the seam from the chest model's lid
    };

    Settings g_settings;

    // Your own seam heights per chest model (model path -> 0..1). Shared with the menu.
    std::mutex                   g_seamTableLock;
    std::map<std::string, float> g_modelSeamHeights;

    // Your glow shape per chest model. Auto = box for chests, round for barrels and the like.
    enum class Shape
    {
        kAuto,
        kBox,    // glowing line around a box
        kRound,  // glowing line around a circle
        kWhole,  // the whole container glows
        kOff,    // no glow for this kind of container
        kFront   // a glowing rectangle on the front only (cabinets, dressers...)
    };
    std::map<std::string, Shape> g_modelShapes;
    std::map<std::string, float> g_modelFrameBottom;  // front frame: bottom edge per model (0..1)
    std::map<std::string, int>   g_modelFrontSide;    // front frame: which side is the front (0..3, steps of 90 degrees)
    std::map<std::string, float> g_modelSize;         // glow line size per model (1 = the model's full outline)

    std::map<std::string, float>                g_modelDepth;        // box line: front-to-back size (1 = full)
    std::map<std::string, float>                g_modelFrameHeight;  // front frame: height (share of the model's height)
    std::map<std::string, std::array<float, 3>> g_modelOffset;       // move left/right, forward/back, up/down (game units)

    float DepthFor(const std::string& a_model, float a_default)
    {
        std::scoped_lock guard(g_seamTableLock);
        auto             it = g_modelDepth.find(a_model);
        return it != g_modelDepth.end() ? it->second : a_default;
    }

    float FrameHeightFor(const std::string& a_model)
    {
        std::scoped_lock guard(g_seamTableLock);
        auto             it = g_modelFrameHeight.find(a_model);
        return it != g_modelFrameHeight.end() ? it->second : NAN;
    }

    std::array<float, 3> OffsetFor(const std::string& a_model)
    {
        std::scoped_lock guard(g_seamTableLock);
        auto             it = g_modelOffset.find(a_model);
        return it != g_modelOffset.end() ? it->second : std::array<float, 3>{ 0.0f, 0.0f, 0.0f };
    }

    float SizeFor(const std::string& a_model)
    {
        std::scoped_lock guard(g_seamTableLock);
        auto             it = g_modelSize.find(a_model);
        return it != g_modelSize.end() ? it->second : 1.0f;
    }

    float FrameBottomFor(const std::string& a_model)
    {
        std::scoped_lock guard(g_seamTableLock);
        auto             it = g_modelFrameBottom.find(a_model);
        return it != g_modelFrameBottom.end() ? it->second : 0.05f;
    }

    int FrontSideFor(const std::string& a_model)
    {
        std::scoped_lock guard(g_seamTableLock);
        auto             it = g_modelFrontSide.find(a_model);
        return it != g_modelFrontSide.end() ? it->second : 0;
    }

    const char* ShapeName(Shape a_shape)
    {
        switch (a_shape) {
        case Shape::kBox:
            return "box";
        case Shape::kRound:
            return "round";
        case Shape::kWhole:
            return "whole";
        case Shape::kOff:
            return "off";
        case Shape::kFront:
            return "front";
        default:
            return "auto";
        }
    }

    std::string Trim(std::string a_text)
    {
        auto notSpace = [](unsigned char c) { return !std::isspace(c); };
        a_text.erase(a_text.begin(), std::find_if(a_text.begin(), a_text.end(), notSpace));
        a_text.erase(std::find_if(a_text.rbegin(), a_text.rend(), notSpace).base(), a_text.end());
        return a_text;
    }

    std::string ToLower(std::string a_text)
    {
        std::transform(a_text.begin(), a_text.end(), a_text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return a_text;
    }

    RE::Color ParseColor(const std::string& a_text, RE::Color a_fallback)
    {
        std::stringstream ss(a_text);
        std::string       part;
        int               values[3]{};
        for (int i = 0; i < 3; ++i) {
            if (!std::getline(ss, part, ',')) {
                return a_fallback;
            }
            try {
                values[i] = std::clamp(std::stoi(Trim(part)), 0, 255);
            } catch (...) {
                return a_fallback;
            }
        }
        return RE::Color(static_cast<std::uint8_t>(values[0]), static_cast<std::uint8_t>(values[1]),
            static_cast<std::uint8_t>(values[2]), 255);
    }

    std::string ColorToText(const RE::Color& a_color)
    {
        return std::to_string(a_color.red) + ", " + std::to_string(a_color.green) + ", " + std::to_string(a_color.blue);
    }

    void LoadSettings()
    {
        std::ifstream file(INI_PATH);
        if (!file) {
            Log("ChestGlow.ini not found, using default settings.");
            return;
        }

        std::unordered_map<std::string, std::string> values;
        std::string                                  line;
        while (std::getline(file, line)) {
            line = Trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') {
                continue;
            }
            auto eq = line.find('=');
            if (eq == std::string::npos) {
                continue;
            }
            values[ToLower(Trim(line.substr(0, eq)))] = Trim(line.substr(eq + 1));
        }

        auto getInt = [&](const char* a_key, int a_fallback) {
            auto it = values.find(a_key);
            if (it == values.end()) return a_fallback;
            try { return std::stoi(it->second); } catch (...) { return a_fallback; }
        };
        auto getFloat = [&](const char* a_key, float a_fallback) {
            auto it = values.find(a_key);
            if (it == values.end()) return a_fallback;
            try { return std::stof(it->second); } catch (...) { return a_fallback; }
        };
        auto getBool = [&](const char* a_key, bool a_fallback) {
            auto it = values.find(a_key);
            if (it == values.end()) return a_fallback;
            auto v = ToLower(it->second);
            return v == "1" || v == "true" || v == "yes" || v == "on";
        };
        auto getColor = [&](const char* a_key, RE::Color a_fallback) {
            auto it = values.find(a_key);
            return it == values.end() ? a_fallback : ParseColor(it->second, a_fallback);
        };

        g_settings.enabled = getBool("enabled", g_settings.enabled);
        for (auto& tier : g_settings.tiers) {
            const std::string key = ToLower(tier.iniName);
            tier.enabled = getBool((key + "enabled").c_str(), tier.enabled);
            tier.from = std::max(0, getInt((key + "from").c_str(), tier.from));
            tier.to = std::max(0, getInt((key + "to").c_str(), tier.to));
            tier.mustBeEnchanted = getBool((key + "mustbeenchanted").c_str(), tier.mustBeEnchanted);
            tier.color = getColor((key + "color").c_str(), tier.color);
        }
        g_settings.artifactsAreLegendary = getBool("artifactsarelegendary", g_settings.artifactsAreLegendary);
        if (auto it = values.find("ignoreweapons"); it != values.end()) {
            g_settings.ignoreWeapons = it->second;
        }
        if (auto it = values.find("glowstyle"); it != values.end()) {  // older setting
            const std::string style = ToLower(it->second);
            g_settings.seamLight = style != "whole";
            g_settings.wholeGlow = style == "whole" || style == "both";
        }
        g_settings.seamLight = getBool("seamglow", g_settings.seamLight);
        g_settings.wholeGlow = getBool("wholeglow", g_settings.wholeGlow);
        g_settings.wholePulse = getBool("wholeglowpulse", g_settings.wholePulse);
        g_settings.lightHeight = std::clamp(getFloat("lightheight", g_settings.lightHeight), -60.0f, 200.0f);
        g_settings.lightPulse = getBool("lightpulse", g_settings.lightPulse);
        g_settings.floorGlow = getBool("floorglow", g_settings.floorGlow);
        g_settings.floorGlowSize = std::clamp(getFloat("floorglowsize", g_settings.floorGlowSize), 0.3f, 5.0f);
        g_settings.floorGlowStrength = std::clamp(getFloat("floorglowstrength", g_settings.floorGlowStrength), 0.05f, 5.0f);
        g_settings.seamGlowStrength = std::clamp(getFloat("seamglowstrength", g_settings.seamGlowStrength), 0.1f, 10.0f);
        g_settings.lightSurroundings = getBool("lightsurroundings", g_settings.lightSurroundings);
        g_settings.seamPulse = getBool("seampulse", g_settings.seamPulse);
        g_settings.pulseTime = std::clamp(getFloat("pulsetime", g_settings.pulseTime), 0.5f, 15.0f);
        g_settings.raysDance = getBool("raysdance", g_settings.raysDance);
        g_settings.auroraRays = getBool("aurorarays", g_settings.auroraRays);
        g_settings.auroraAccent = getBool("auroraaccent", g_settings.auroraAccent);
        g_settings.accentHeight = std::clamp(getFloat("auroraaccentheight", g_settings.accentHeight), -40.0f, 80.0f);
        g_settings.accentSize = std::clamp(getFloat("auroraaccentsize", g_settings.accentSize), 0.2f, 3.0f);
        g_settings.danceSpeed = std::clamp(getFloat("dancespeed", g_settings.danceSpeed), 0.1f, 5.0f);
        g_settings.danceAmount = std::clamp(getFloat("danceamount", g_settings.danceAmount), 0.0f, 3.0f);
        g_settings.lightRadius = std::clamp(getFloat("lightradius", g_settings.lightRadius), 30.0f, 1000.0f);
        g_settings.lightBrightness = std::clamp(getFloat("lightbrightness", g_settings.lightBrightness), 0.1f, 10.0f);
        g_settings.seamHeight = std::clamp(getFloat("seamheight", g_settings.seamHeight), 0.0f, 1.0f);
        g_settings.glowStrength = std::clamp(getFloat("glowstrength", g_settings.glowStrength), 0.0f, 1.0f);
        g_settings.pulseSpeed = std::max(0.0f, getFloat("pulsespeed", g_settings.pulseSpeed));
        g_settings.showConsoleMessages = getBool("showconsolemessages", g_settings.showConsoleMessages);
        g_settings.detailedLog = getBool("detailedlog", g_settings.detailedLog);
        g_settings.scanRadius = std::clamp(getFloat("scanradius", g_settings.scanRadius), 500.0f, 10000.0f);
        g_settings.scanInterval = std::clamp(getFloat("scaninterval", g_settings.scanInterval), 0.5f, 10.0f);
        if (auto it = values.find("glowtexture"); it != values.end()) {
            g_settings.glowTexture = it->second;
        }
        g_settings.autoDetectSeam = getBool("autodetectseam", g_settings.autoDetectSeam);

        // [SeamHeights]: any key that is a .nif model path.
        {
            std::scoped_lock guard(g_seamTableLock);
            g_modelSeamHeights.clear();
            g_modelShapes.clear();
            g_modelFrameBottom.clear();
            g_modelFrontSide.clear();
            g_modelSize.clear();
            g_modelDepth.clear();
            g_modelFrameHeight.clear();
            g_modelOffset.clear();
            for (auto& [key, value] : values) {
                if (key.rfind("depth:", 0) == 0) {
                    try {
                        g_modelDepth[key.substr(6)] = std::clamp(std::stof(value), 0.1f, 2.0f);
                    } catch (...) {
                    }
                } else if (key.rfind("frameheight:", 0) == 0) {
                    try {
                        g_modelFrameHeight[key.substr(12)] = std::clamp(std::stof(value), 0.01f, 1.0f);
                    } catch (...) {
                    }
                } else if (key.rfind("offset:", 0) == 0) {
                    std::stringstream    ss(value);
                    std::string          part;
                    std::array<float, 3> offset{};
                    bool                 ok = true;
                    for (auto& v : offset) {
                        try {
                            ok = ok && std::getline(ss, part, ',');
                            v = ok ? std::clamp(std::stof(Trim(part)), -100.0f, 100.0f) : 0.0f;
                        } catch (...) {
                            ok = false;
                        }
                    }
                    if (ok) {
                        g_modelOffset[key.substr(7)] = offset;
                    }
                } else if (key.rfind("size:", 0) == 0) {
                    try {
                        g_modelSize[key.substr(5)] = std::clamp(std::stof(value), 0.1f, 2.0f);
                    } catch (...) {
                    }
                } else if (key.rfind("framebottom:", 0) == 0) {
                    try {
                        g_modelFrameBottom[key.substr(12)] = std::clamp(std::stof(value), 0.0f, 1.0f);
                    } catch (...) {
                    }
                } else if (key.rfind("frontside:", 0) == 0) {
                    try {
                        g_modelFrontSide[key.substr(10)] = ((std::stoi(value) % 4) + 4) % 4;
                    } catch (...) {
                    }
                } else if (key.rfind("flipfront:", 0) == 0) {  // older setting: the opposite side
                    const std::string v = ToLower(value);
                    if (v == "true" || v == "1" || v == "yes") {
                        g_modelFrontSide.try_emplace(key.substr(10), 2);
                    }
                } else if (key.rfind("shape:", 0) == 0) {
                    const std::string v = ToLower(value);
                    const Shape shape = v == "box" ? Shape::kBox : v == "round" ? Shape::kRound : v == "whole" ? Shape::kWhole :
                                        v == "off" ? Shape::kOff : v == "front" ? Shape::kFront : Shape::kAuto;
                    if (shape != Shape::kAuto) {
                        g_modelShapes[key.substr(6)] = shape;
                    }
                } else if (key.size() > 4 && key.ends_with(".nif")) {
                    try {
                        g_modelSeamHeights[key] = std::clamp(std::stof(value), 0.0f, 1.0f);
                    } catch (...) {
                    }
                }
            }
            if (!g_modelSeamHeights.empty()) {
                Log("Loaded your seam heights for " + std::to_string(g_modelSeamHeights.size()) + " chest model(s).");
            }
        }

        std::string summary = "Settings loaded.";
        for (const auto& tier : g_settings.tiers) {
            summary += std::string(" ") + tier.name + ": " + std::to_string(tier.from) + " to " + std::to_string(tier.to) +
                       (tier.enabled ? "" : " (off)") + ".";
        }
        Log(summary);
    }

    bool SaveSettings()
    {
        std::ofstream file(INI_PATH, std::ios::trunc);
        if (!file) {
            Log("ERROR: could not save ChestGlow.ini.");
            return false;
        }
        auto b = [](bool a_value) { return a_value ? "true" : "false"; };
        file << "; =========================================================\n"
             << ";  Chest Glow settings (saved from the in-game menu)\n"
             << ";  Edit with Notepad or in-game. Lines starting with ; are notes.\n"
             << "; =========================================================\n\n"
             << "[General]\n"
             << "; Turn the whole mod on or off.\n"
             << "Enabled = " << b(g_settings.enabled) << "\n\n"
             << "; Each tier is a gold range: From and To are both included.\n"
             << "; If ranges overlap, the better tier wins. A chest glows in the\n"
             << "; color of the best tier inside it. Colors are Red, Green, Blue (0 to 255).\n"
             << "; MustBeEnchanted = true means only enchanted weapons can be in that tier.\n\n";
        for (const auto& tier : g_settings.tiers) {
            const std::string n = tier.iniName;
            file << "[" << n << "]\n"
                 << n << "Enabled = " << b(tier.enabled) << "\n"
                 << n << "From = " << tier.from << "\n"
                 << n << "To = " << tier.to << "\n"
                 << n << "MustBeEnchanted = " << b(tier.mustBeEnchanted) << "\n"
                 << n << "Color = " << ColorToText(tier.color) << "\n\n";
        }
        file << "[Rules]\n"
             << "; Daedric artifacts always count as Legendary, whatever their value.\n"
             << "ArtifactsAreLegendary = " << b(g_settings.artifactsAreLegendary) << "\n"
             << "; Weapons whose name contains any of these (comma separated) are ignored.\n"
             << "IgnoreWeapons = " << g_settings.ignoreWeapons << "\n\n"
             << "[Glow]\n"
             << "; SeamGlow = glowing line and rays at the lid seam. WholeGlow = the whole container glows.\n"
             << "; Either, both or neither.\n"
             << "SeamGlow = " << b(g_settings.seamLight) << "\n"
             << "WholeGlow = " << b(g_settings.wholeGlow) << "\n"
             << "; How bright the seam glow and rays are.\n"
             << "SeamGlowStrength = " << g_settings.seamGlowStrength << "\n"
             << "; Fade the seam glow from off to full and back. PulseTime = seconds for one fade.\n"
             << "SeamPulse = " << b(g_settings.seamPulse) << "\n"
             << "PulseTime = " << g_settings.pulseTime << "\n"
             << "; Make the light rays sway and stretch. Speed: 1 = normal. Amount: 1 = normal, 0 = still.\n"
             << "RaysDance = " << b(g_settings.raysDance) << "\n"
             << "DanceSpeed = " << g_settings.danceSpeed << "\n"
             << "DanceAmount = " << g_settings.danceAmount << "\n"
             << "; Aurora: soft curtains of light instead of separate rays, with slowly drifting streaks.\n"
             << "; AuroraAccent adds a fainter, higher layer in a shifted color (pink above purple, teal above green).\n"
             << "AuroraRays = " << b(g_settings.auroraRays) << "\n"
             << "AuroraAccent = " << b(g_settings.auroraAccent) << "\n"
             << "; Accent layer: raise or lower it (game units), and make it taller or shorter (1 = normal).\n"
             << "AuroraAccentHeight = " << g_settings.accentHeight << "\n"
             << "AuroraAccentSize = " << g_settings.accentSize << "\n"
             << "; Real colored light around the container. It lights walls and floor alike; raise\n"
             << "; LightHeight (game units) to light the walls more and the floor less.\n"
             << "LightSurroundings = " << b(g_settings.lightSurroundings) << "\n"
             << "; That light: how far it reaches (about 70 = 1 meter) and how bright it is.\n"
             << "LightRadius = " << g_settings.lightRadius << "\n"
             << "LightBrightness = " << g_settings.lightBrightness << "\n"
             << "LightHeight = " << g_settings.lightHeight << "\n"
             << "; The light fades with the glow's pulse (same PulseTime).\n"
             << "LightPulse = " << b(g_settings.lightPulse) << "\n"
             << "; A soft pool of colored light on the floor under the container (floor only).\n"
             << "FloorGlow = " << b(g_settings.floorGlow) << "\n"
             << "FloorGlowSize = " << g_settings.floorGlowSize << "\n"
             << "FloorGlowStrength = " << g_settings.floorGlowStrength << "\n"
             << "; Where the seam is, as a share of the chest's height (0 = bottom, 1 = top).\n"
             << "SeamHeight = " << g_settings.seamHeight << "\n"
             << "; Whole-chest glow: how bright the glow is, from 0.0 (faint) to 1.0 (strong).\n"
             << "GlowStrength = " << g_settings.glowStrength << "\n"
             << "; Whether the whole-container glow pulses, and how fast.\n"
             << "WholeGlowPulse = " << b(g_settings.wholePulse) << "\n"
             << "PulseSpeed = " << g_settings.pulseSpeed << "\n"
             << "; Leave empty for the automatic pick, or paste a texture name from ChestGlow.log.\n"
             << "GlowTexture = " << g_settings.glowTexture << "\n\n"
             << "[Debug]\n"
             << "; If true, the ~ console prints a line each time a chest starts glowing.\n"
             << "ShowConsoleMessages = " << b(g_settings.showConsoleMessages) << "\n"
             << "; If true, ChestGlow.log records every chest check (for troubleshooting).\n"
             << "DetailedLog = " << b(g_settings.detailedLog) << "\n\n"
             << "[Performance]\n"
             << "; How far around you the mod looks for containers (Skyrim units; about 70 = 1 meter).\n"
             << "ScanRadius = " << g_settings.scanRadius << "\n"
             << "; Seconds between looks.\n"
             << "ScanInterval = " << g_settings.scanInterval << "\n\n"
             << "[SeamHeights]\n"
             << "; Find each chest model's seam from its lid automatically.\n"
             << "AutoDetectSeam = " << b(g_settings.autoDetectSeam) << "\n"
             << "; Your own seam height per chest model (set these in-game from the menu).\n";
        {
            std::scoped_lock guard(g_seamTableLock);
            for (auto& [model, height] : g_modelSeamHeights) {
                file << model << " = " << height << "\n";
            }
            file << "; Your glow shape per chest model: box, round, front (a frame on the front only),\n"
                 << "; whole (the whole container glows) or off.\n";
            for (auto& [model, shape] : g_modelShapes) {
                file << "Shape:" << model << " = " << ShapeName(shape) << "\n";
            }
            file << "; Front frame: where its bottom edge is (0..1), and which side is the front (0-3).\n";
            for (auto& [model, bottom] : g_modelFrameBottom) {
                file << "FrameBottom:" << model << " = " << bottom << "\n";
            }
            for (auto& [model, side] : g_modelFrontSide) {
                if (side != 0) {
                    file << "FrontSide:" << model << " = " << side << "\n";
                }
            }
            file << "; Glow line size per model (1 = the model's full outline; for front frames, the width).\n";
            for (auto& [model, size] : g_modelSize) {
                file << "Size:" << model << " = " << size << "\n";
            }
            file << "; Box lines: front-to-back size. Front frames: height (share of the model's height).\n"
                 << "; Offset: move left/right, forward/back, up/down in game units (not for round rings).\n";
            for (auto& [model, depth] : g_modelDepth) {
                file << "Depth:" << model << " = " << depth << "\n";
            }
            for (auto& [model, height] : g_modelFrameHeight) {
                file << "FrameHeight:" << model << " = " << height << "\n";
            }
            for (auto& [model, offset] : g_modelOffset) {
                file << "Offset:" << model << " = " << offset[0] << ", " << offset[1] << ", " << offset[2] << "\n";
            }
        }
        Log("Settings saved to ChestGlow.ini.");
        return true;
    }

    // ---------------------------------------------------------------
    //  Rarity rules
    // ---------------------------------------------------------------
    // A tier is identified by its position in the list: 0 = Legendary (best),
    // 1 = Epic, 2 = Common. NO_TIER means "doesn't glow".
    constexpr int NO_TIER = TIER_COUNT;

    const char* TierName(int a_tier)
    {
        return a_tier < TIER_COUNT ? g_settings.tiers[a_tier].name : "None (no glow)";
    }

    // Which tier a single weapon belongs to. Lower number = better.
    int GetWeaponTier(int a_value, bool a_enchanted, bool a_artifact)
    {
        if (a_artifact && g_settings.tiers[0].enabled) {
            return 0;  // Legendary
        }
        for (int i = 0; i < TIER_COUNT; ++i) {
            const auto& tier = g_settings.tiers[i];
            if (!tier.enabled || (tier.mustBeEnchanted && !a_enchanted)) {
                continue;
            }
            if (a_value >= tier.from && a_value <= tier.to) {
                return i;  // first match is the best, because the list is best-first
            }
        }
        return NO_TIER;
    }

    struct ChestReport
    {
        int         tier = NO_TIER;
        std::string chestName;
        std::string weaponName;  // the weapon that decided the color
        int         weaponValue = 0;
        bool        weaponEnchanted = false;
        bool        weaponIsArtifact = false;
        int         weaponsFound = 0;
    };

    // What the menu shows under "Last chest checked".
    std::mutex  g_reportLock;
    ChestReport g_lastReport;
    bool        g_hasReport = false;

    bool IsIgnoredWeapon(const char* a_name)
    {
        if (!a_name || !*a_name) {
            return false;
        }
        const std::string name = ToLower(a_name);
        std::string       list = g_settings.ignoreWeapons;
        std::size_t       start = 0;
        while (start <= list.size()) {
            std::size_t end = list.find(',', start);
            if (end == std::string::npos) {
                end = list.size();
            }
            const std::string word = ToLower(Trim(list.substr(start, end - start)));
            if (!word.empty() && name.find(word) != std::string::npos) {
                return true;
            }
            start = end + 1;
        }
        return false;
    }

    ChestReport CheckChest(RE::TESObjectREFR* a_chest)
    {
        ChestReport report;
        report.chestName = a_chest->GetName() ? a_chest->GetName() : "";

        // Only look at weapons.
        auto inventory = a_chest->GetInventory([](RE::TESBoundObject& a_obj) { return a_obj.IsWeapon(); });

        for (auto& [object, data] : inventory) {
            auto& [count, entry] = data;
            if (count <= 0 || !entry) {
                continue;
            }
            auto* weapon = object->As<RE::TESObjectWEAP>();
            if (!weapon || IsIgnoredWeapon(weapon->GetName())) {
                continue;
            }
            ++report.weaponsFound;

            const int  value = entry->GetValue();
            const bool enchanted = entry->IsEnchanted() || weapon->formEnchanting != nullptr;
            const bool artifact = g_settings.artifactsAreLegendary && weapon->HasKeywordString("DaedricArtifact");

            const int tier = GetWeaponTier(value, enchanted, artifact);

            // Keep the best weapon (best tier, then highest value) as the "reason".
            const bool better = tier < report.tier || (tier == report.tier && value > report.weaponValue);
            if (better || report.weaponName.empty()) {
                report.tier = std::min(report.tier, tier);
                report.weaponName = weapon->GetName() ? weapon->GetName() : "(unnamed)";
                report.weaponValue = value;
                report.weaponEnchanted = enchanted;
                report.weaponIsArtifact = artifact;
            }
        }
        return report;
    }

    // ---------------------------------------------------------------
    //  The two glow effects (built in code, no Creation Kit needed)
    // ---------------------------------------------------------------
    RE::TESEffectShader* g_shaders[TIER_COUNT] = {};  // one glow per tier
    std::string          g_textureInUse;

    bool IsOurShader(const RE::TESEffectShader* a_shader)
    {
        return a_shader && std::find(std::begin(g_shaders), std::end(g_shaders), a_shader) != std::end(g_shaders);
    }

    bool ShadersReady()
    {
        return std::all_of(std::begin(g_shaders), std::end(g_shaders), [](auto* s) { return s != nullptr; });
    }

    // Find a vanilla glow effect to borrow textures from, so ours renders properly.
    RE::TESEffectShader* FindTemplateShader()
    {
        auto* dataHandler = RE::TESDataHandler::GetSingleton();
        if (!dataHandler) {
            return nullptr;
        }

        auto containsAny = [](const std::string& a_text, std::initializer_list<const char*> a_words) {
            for (auto* word : a_words) {
                if (a_text.find(word) != std::string::npos) {
                    return true;
                }
            }
            return false;
        };

        RE::TESEffectShader*  preferred = nullptr;
        RE::TESEffectShader*  fallback = nullptr;
        std::set<std::string> seen;

        Log("Textures you can use for GlowTexture in ChestGlow.ini:");
        for (auto* shader : dataHandler->GetFormArray<RE::TESEffectShader>()) {
            if (!shader || shader->fillTexture.textureName.empty()) {
                continue;
            }
            if (shader->data.flags.any(RE::EffectShaderData::Flags::kDisableTextureShader)) {
                continue;
            }
            std::string original = shader->fillTexture.textureName.c_str();
            std::string name = ToLower(original);

            if (seen.insert(name).second) {
                Log("  " + original);
            }

            // Skip elemental textures (lightning, fire, ice...). They have their own
            // strong colors and patterns that drown out ours.
            if (containsAny(name, { "shock", "lightning", "fire", "flame", "frost", "ice", "blood", "burn", "lava",
                                      "smoke", "poison", "spark", "drain", "absorb" })) {
                continue;
            }

            // Plain, soft textures tint cleanly to any color, so prefer those.
            if (!preferred && containsAny(name, { "white", "grey", "gray", "glow", "blank", "gradient", "soft", "smooth" })) {
                preferred = shader;
            }
            if (!fallback) {
                fallback = shader;
            }
        }
        return preferred ? preferred : fallback;
    }

    // Applies our color, brightness and pulse settings to a glow effect.
    void ApplyLook(RE::TESEffectShader* a_shader, RE::Color a_color)
    {
        if (!a_shader) {
            return;
        }
        auto& d = a_shader->data;

        d.fillTextureEffectColorKey1 = a_color;
        d.fillTextureEffectColorKey2 = a_color;
        d.fillTextureEffectColorKey3 = a_color;
        d.edgeEffectColor = a_color;
        d.edgeColor = a_color;

        // Fade in quickly, then stay on (persistent) with a gentle pulse.
        const float strength = g_settings.glowStrength;
        const bool  pulsing = g_settings.wholePulse && g_settings.pulseSpeed > 0.0f;
        const float pulse = pulsing ? strength * 0.3f : 0.0f;

        d.fillTextureEffectAlphaFadeInTime = 0.5f;
        d.fillTextureEffectFullAlphaTime = 0.0f;
        d.fillTextureEffectAlphaFadeOutTime = 0.5f;
        d.fillTextureEffectFullAlphaRatio = strength;
        d.fillTextureEffectPersistentAlphaRatio = strength * 0.6f;
        d.fillTextureEffectAlphaPulseAmplitude = pulse;
        d.fillTextureEffectAlphaPulseFrequency = g_settings.pulseSpeed;

        d.edgeEffectAlphaFadeInTime = 0.5f;
        d.edgeEffectFullAlphaTime = 0.0f;
        d.edgeEffectAlphaFadeOutTime = 0.5f;
        d.edgeEffectFullAlphaRatio = strength;
        d.edgeEffectPersistentAlphaRatio = strength;
        d.edgeEffectAlphaPulseAmplitude = pulse;
        d.edgeEffectAlphaPulseFrequency = g_settings.pulseSpeed;
    }

    RE::TESEffectShader* MakeGlowShader(RE::TESEffectShader* a_template, RE::Color a_color)
    {
        auto* factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::TESEffectShader>();
        if (!factory) {
            return nullptr;
        }
        auto* shader = static_cast<RE::TESEffectShader*>(factory->Create());
        if (!shader) {
            return nullptr;
        }

        // Start from the vanilla effect's settings and texture...
        shader->data = a_template->data;
        shader->fillTexture.textureName = a_template->fillTexture.textureName;
        if (!g_settings.glowTexture.empty()) {
            shader->fillTexture.textureName = g_settings.glowTexture.c_str();
        }
        // No borrowed color palette: it would override our colors.
        shader->membranePaletteTexture.textureName = "";
        shader->holesTexture.textureName = "";
        shader->particleShaderTexture.textureName = "";

        auto& d = shader->data;
        d.flags.reset(RE::EffectShaderData::Flags::kGreyscaleToColor);

        // ...then turn off sparkle particles and debris, which would look messy on chests.
        d.flags.set(RE::EffectShaderData::Flags::kDisableParticleShader);
        d.flags.reset(RE::EffectShaderData::Flags::kSkinOnly, RE::EffectShaderData::Flags::kIgnoreWeapons);
        d.addonModels = nullptr;
        d.ambientSound = nullptr;
        if (d.edgeEffectFallOff <= 0.0f) {
            d.edgeEffectFallOff = 1.0f;
        }
        if (d.colorScale <= 0.0f) {
            d.colorScale = 1.0f;
        }

        ApplyLook(shader, a_color);
        return shader;
    }

    bool CreateShaders()
    {
        auto* templ = FindTemplateShader();
        if (!templ) {
            Log("ERROR: could not find a vanilla effect to base the glow on.");
            return false;
        }
        Log(std::string("Borrowing settings from the effect with texture: ") + templ->fillTexture.textureName.c_str());
        g_textureInUse = templ->fillTexture.textureName.c_str();
        if (!g_settings.glowTexture.empty()) {
            Log("Using your GlowTexture from ChestGlow.ini instead: " + g_settings.glowTexture);
            g_textureInUse = g_settings.glowTexture;
        }

        for (int i = 0; i < TIER_COUNT; ++i) {
            g_shaders[i] = MakeGlowShader(templ, g_settings.tiers[i].color);
        }
        if (!ShadersReady()) {
            Log("ERROR: could not create the glow effects.");
            return false;
        }
        Log("Glow effects created.");
        return true;
    }

    // ---------------------------------------------------------------
    //  Turning the glow on and off
    // ---------------------------------------------------------------

    // Asks the game to play an effect on an object.
    RE::ShaderReferenceEffect* PlayShader(RE::TESObjectREFR* a_ref, RE::TESEffectShader* a_shader, float a_duration)
    {
        return a_ref->ApplyEffectShader(a_shader, a_duration);
    }

    // ---------------------------------------------------------------
    //  Seam light: a real colored light placed at the chest's lid seam.
    //  It's attached to the chest's 3D model, so it's never saved into
    //  your save file and disappears with the chest's model.
    // ---------------------------------------------------------------
    RE::TESObjectLIGH* g_lightForms[TIER_COUNT] = {};

    void ApplyLightLook(RE::TESObjectLIGH* a_light, RE::Color a_color)
    {
        if (!a_light) {
            return;
        }
        a_light->data.color = a_color;
        a_light->data.radius = static_cast<std::uint32_t>(g_settings.lightRadius);
        a_light->data.fallofExponent = 1.0f;
        a_light->fade = g_settings.lightBrightness;
    }

    bool CreateLightForms()
    {
        auto* factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::TESObjectLIGH>();
        if (!factory) {
            return false;
        }
        for (int i = 0; i < TIER_COUNT; ++i) {
            g_lightForms[i] = static_cast<RE::TESObjectLIGH*>(factory->Create());
            ApplyLightLook(g_lightForms[i], g_settings.tiers[i].color);
        }
        return std::all_of(std::begin(g_lightForms), std::end(g_lightForms), [](auto* l) { return l != nullptr; });
    }

    // The game's own light functions (the same ones Light Placer uses).
    RE::NiAVObject* GenDynamicLight(RE::TESObjectLIGH* a_light, RE::TESObjectREFR* a_ref, RE::NiNode* a_node)
    {
        return a_light->GenDynamic(a_ref, a_node, true, true, false);
    }

    void RemoveFromLighting(RE::NiAVObject* a_light)
    {
        auto* shadowSceneNode = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
        auto* light = a_light ? netimmerse_cast<RE::NiLight*>(a_light) : nullptr;
        if (shadowSceneNode && light) {
            shadowSceneNode->RemoveLight(light);
        }
    }

    // One light ray on a chest, and how it moves.
    struct Ray
    {
        RE::NiPointer<RE::NiNode> node;
        float                     yaw = 0.0f;     // which way it faces (outward from its side)
        float                     tilt = 0.0f;    // how far its top leans away from the chest
        float                     lean = 0.0f;    // fans out toward the chest's ends
        float                     height = 1.0f;  // its normal size
        float                     phase = 0.0f;   // so rays don't all move together
        float                     rate = 1.0f;    // each ray moves at a slightly different pace
        float                     swing = 1.0f;   // how far it sways (curtains sway gently)
    };

    // Containers around you that the nearby scan checks. Filled from the game's "area loaded"
    // signal (see CellAttachListener below) and whenever a chest is seen any other way
    // (pointed at, opened, items moved, came into view). Main thread only.
    std::unordered_set<RE::FormID> g_nearbyContainers;

    // A glowing material, how bright it is compared to the rest, and how fast its streaks drift.
    struct GlowMaterial
    {
        RE::BSEffectShaderMaterial* material = nullptr;
        float                       brightness = 1.0f;
        float                       drift = 0.0f;
    };

    struct SeamLight
    {
        RE::NiPointer<RE::NiNode>     node;
        RE::NiPointer<RE::NiAVObject> light;
        RE::NiAVObject*               root = nullptr;  // the chest model it was attached to
        int                           tier = NO_TIER;
        std::vector<Ray>              rays;
        std::vector<GlowMaterial>     materials;  // for the pulse and the drifting streaks
    };
    std::unordered_map<RE::FormID, SeamLight> g_seamLights;  // main thread only

    void RemoveSeamLight(RE::FormID a_chestID)
    {
        auto it = g_seamLights.find(a_chestID);
        if (it == g_seamLights.end()) {
            return;
        }
        auto& entry = it->second;
        if (entry.light) {
            RemoveFromLighting(entry.light.get());
        }
        if (entry.node && entry.node->parent) {
            entry.node->parent->DetachChild(entry.node.get());
        }
        g_seamLights.erase(it);
    }

    void RemoveAllSeamLights()
    {
        std::vector<RE::FormID> ids;
        for (auto& [id, entry] : g_seamLights) {
            ids.push_back(id);
        }
        for (auto id : ids) {
            RemoveSeamLight(id);
        }
    }

    // Is this chest's seam light still in place? (Its model may have reloaded.)
    bool SeamLightValid(RE::TESObjectREFR* a_chest, const SeamLight& a_entry)
    {
        return a_entry.node && a_entry.node->parent && a_chest->Get3D() == a_entry.root;
    }

    // ---- The glowing seam model (meshes\ChestGlow\Seam<Tier>.nif) ----
    const char* SEAM_MODELS[TIER_COUNT] = {
        "ChestGlow\\SeamLegendary.nif",
        "ChestGlow\\SeamEpic.nif",
        "ChestGlow\\SeamCommon.nif",
    };
    const char* RAY_MODELS[TIER_COUNT] = {
        "ChestGlow\\SeamRayLegendary.nif",
        "ChestGlow\\SeamRayEpic.nif",
        "ChestGlow\\SeamRayCommon.nif",
    };
    const char* RING_MODELS[TIER_COUNT] = {
        "ChestGlow\\SeamRingLegendary.nif",
        "ChestGlow\\SeamRingEpic.nif",
        "ChestGlow\\SeamRingCommon.nif",
    };
    RE::NiPointer<RE::NiNode> g_seamTemplates[TIER_COUNT];
    RE::NiPointer<RE::NiNode> g_rayTemplates[TIER_COUNT];
    RE::NiPointer<RE::NiNode> g_ringTemplates[TIER_COUNT];
    bool                      g_ringModelMissing = false;
    const char* LINE_MODELS[TIER_COUNT] = {
        "ChestGlow\\SeamLineLegendary.nif",
        "ChestGlow\\SeamLineEpic.nif",
        "ChestGlow\\SeamLineCommon.nif",
    };
    RE::NiPointer<RE::NiNode> g_lineTemplates[TIER_COUNT];
    bool                      g_lineModelMissing = false;
    bool                      g_seamModelMissing = false;
    bool                      g_rayModelMissing = false;

    // The game's own model loader and copier (same ones Light Placer uses).
    RE::NiNode* LoadModel(const char* a_path)
    {
        RE::NiPointer<RE::NiNode>              model;
        const RE::BSModelDB::DBTraits::ArgsType args{};
        if (RE::BSModelDB::Demand(a_path, model, args) != RE::BSResource::ErrorCode::kNone || !model) {
            return nullptr;
        }
        auto* result = model.get();
        result->IncRefCount();  // keep it alive after 'model' goes away
        return result;
    }

    RE::NiAVObject* CloneModel(RE::NiAVObject* a_model)
    {
        return static_cast<RE::NiAVObject*>(a_model->Clone());
    }

    RE::NiNode* GetSeamTemplate(int a_tier)
    {
        if (!g_seamTemplates[a_tier] && !g_seamModelMissing) {
            auto* model = LoadModel(SEAM_MODELS[a_tier]);
            if (!model) {
                g_seamModelMissing = true;
                Log(std::string("ERROR: could not load meshes\\") + SEAM_MODELS[a_tier] +
                    ". Is the Chest Glow assets folder installed? Using whole-chest glow instead.");
                return nullptr;
            }
            g_seamTemplates[a_tier].reset(model);
            model->DecRefCount();  // the NiPointer holds it now
            Log(std::string("Loaded seam model ") + SEAM_MODELS[a_tier]);
        }
        return g_seamTemplates[a_tier].get();
    }

    RE::NiNode* GetRingTemplate(int a_tier)
    {
        if (!g_ringTemplates[a_tier] && !g_ringModelMissing) {
            auto* model = LoadModel(RING_MODELS[a_tier]);
            if (!model) {
                g_ringModelMissing = true;
                Log(std::string("ERROR: could not load meshes\\") + RING_MODELS[a_tier] + ". Round containers will use the box glow.");
                return nullptr;
            }
            g_ringTemplates[a_tier].reset(model);
            model->DecRefCount();
            Log(std::string("Loaded ring model ") + RING_MODELS[a_tier]);
        }
        return g_ringTemplates[a_tier].get();
    }

    RE::NiNode* GetLineTemplate(int a_tier)
    {
        if (!g_lineTemplates[a_tier] && !g_lineModelMissing) {
            auto* model = LoadModel(LINE_MODELS[a_tier]);
            if (!model) {
                g_lineModelMissing = true;
                Log(std::string("ERROR: could not load meshes\\") + LINE_MODELS[a_tier] + ". Cabinets will use the box glow.");
                return nullptr;
            }
            g_lineTemplates[a_tier].reset(model);
            model->DecRefCount();
            Log(std::string("Loaded line model ") + LINE_MODELS[a_tier]);
        }
        return g_lineTemplates[a_tier].get();
    }

    RE::NiNode* GetRayTemplate(int a_tier)
    {
        if (!g_rayTemplates[a_tier] && !g_rayModelMissing) {
            auto* model = LoadModel(RAY_MODELS[a_tier]);
            if (!model) {
                g_rayModelMissing = true;
                Log(std::string("ERROR: could not load meshes\\") + RAY_MODELS[a_tier] + ". The seam will glow without rays.");
                return nullptr;
            }
            g_rayTemplates[a_tier].reset(model);
            model->DecRefCount();
            Log(std::string("Loaded ray model ") + RAY_MODELS[a_tier]);
        }
        return g_rayTemplates[a_tier].get();
    }

    // ---- Floor glow: a soft pool of light on the floor ----
    RE::NiPointer<RE::NiNode> g_poolTemplates[TIER_COUNT];
    bool                      g_poolModelMissing = false;

    RE::NiNode* GetPoolTemplate(int a_tier)
    {
        static const char* paths[TIER_COUNT] = { "ChestGlow\\FloorPoolLegendary.nif", "ChestGlow\\FloorPoolEpic.nif",
            "ChestGlow\\FloorPoolCommon.nif" };
        if (!g_poolTemplates[a_tier] && !g_poolModelMissing) {
            auto* model = LoadModel(paths[a_tier]);
            if (!model) {
                g_poolModelMissing = true;
                Log(std::string("ERROR: could not load meshes\\") + paths[a_tier] + ". No floor glow.");
                return nullptr;
            }
            g_poolTemplates[a_tier].reset(model);
            model->DecRefCount();
        }
        return g_poolTemplates[a_tier].get();
    }

    // ---- Aurora curtain panels: 3 variants per tier, plus the accent layer ----
    std::unordered_map<std::string, RE::NiPointer<RE::NiNode>> g_auroraTemplates;
    bool                                                       g_auroraModelMissing = false;

    RE::NiNode* GetAuroraTemplate(bool a_accent, int a_tier, int a_variant)
    {
        static const char* tierNames[TIER_COUNT] = { "Legendary", "Epic", "Common" };
        const std::string   path = std::string("ChestGlow\\") + (a_accent ? "AuroraAccent" : "AuroraCurtain") +
                                 tierNames[a_tier] + std::to_string(a_variant + 1) + ".nif";
        if (auto it = g_auroraTemplates.find(path); it != g_auroraTemplates.end()) {
            return it->second.get();
        }
        if (g_auroraModelMissing) {
            return nullptr;
        }
        auto* model = LoadModel(path.c_str());
        if (!model) {
            g_auroraModelMissing = true;
            Log("ERROR: could not load meshes\\" + path + ". Using classic rays instead.");
            return nullptr;
        }
        g_auroraTemplates[path].reset(model);
        model->DecRefCount();
        return model;
    }

    // The accent color: the tier color with its hue shifted, like the pink above
    // purple or the teal above green in an aurora. Warm colors shift toward orange.
    RE::Color AccentColor(RE::Color a_color)
    {
        float r = a_color.red / 255.0f, g = a_color.green / 255.0f, b = a_color.blue / 255.0f;
        const float high = std::max({ r, g, b }), low = std::min({ r, g, b }), range = high - low;
        float       hue = 0.0f;
        if (range > 0.0001f) {
            if (high == r) {
                hue = 60.0f * std::fmod((g - b) / range, 6.0f);
            } else if (high == g) {
                hue = 60.0f * ((b - r) / range + 2.0f);
            } else {
                hue = 60.0f * ((r - g) / range + 4.0f);
            }
        }
        if (hue < 0.0f) {
            hue += 360.0f;
        }
        hue += (hue >= 20.0f && hue <= 90.0f) ? -30.0f : 50.0f;
        hue = std::fmod(hue + 360.0f, 360.0f);
        const float saturation = high > 0.0f ? range / high : 0.0f, value = high;
        const float c = value * saturation, x = c * (1.0f - std::fabs(std::fmod(hue / 60.0f, 2.0f) - 1.0f)), m = value - c;
        float       rr = 0, gg = 0, bb = 0;
        switch (static_cast<int>(hue / 60.0f) % 6) {
        case 0: rr = c, gg = x; break;
        case 1: rr = x, gg = c; break;
        case 2: gg = c, bb = x; break;
        case 3: gg = x, bb = c; break;
        case 4: rr = x, bb = c; break;
        default: rr = c, bb = x; break;
        }
        auto toByte = [](float v) { return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        return RE::Color(toByte(rr + m), toByte(gg + m), toByte(bb + m), 255);
    }

    // ---- Rotation helpers (for placing and moving the rays) ----
    RE::NiMatrix3 RotX(float a)
    {
        RE::NiMatrix3 m;
        const float   c = std::cos(a), s = std::sin(a);
        m.entry[1][1] = c, m.entry[1][2] = -s, m.entry[2][1] = s, m.entry[2][2] = c;
        return m;
    }
    RE::NiMatrix3 RotY(float a)
    {
        RE::NiMatrix3 m;
        const float   c = std::cos(a), s = std::sin(a);
        m.entry[0][0] = c, m.entry[0][2] = s, m.entry[2][0] = -s, m.entry[2][2] = c;
        return m;
    }
    RE::NiMatrix3 RotZ(float a)
    {
        RE::NiMatrix3 m;
        const float   c = std::cos(a), s = std::sin(a);
        m.entry[0][0] = c, m.entry[0][1] = -s, m.entry[1][0] = s, m.entry[1][1] = c;
        return m;
    }

    float SecondsNow()
    {
        using clock = std::chrono::steady_clock;
        static const auto start = clock::now();
        return std::chrono::duration<float>(clock::now() - start).count();
    }

    // Puts a ray in its pose for time a_time: swaying side to side and stretching up and down.
    void PoseRay(Ray& a_ray, float a_time)
    {
        float sway = 0.0f;
        float stretch = 1.0f;
        if (g_settings.raysDance && g_settings.danceAmount > 0.0f) {
            const float t = a_time * g_settings.danceSpeed * a_ray.rate;
            const float amount = g_settings.danceAmount;
            // Two waves mixed together so the motion doesn't look mechanical.
            sway = amount * 0.22f * a_ray.swing * (std::sin(t * 1.7f + a_ray.phase) * 0.7f + std::sin(t * 2.9f + a_ray.phase * 1.3f) * 0.3f);
            stretch = 1.0f + amount * 0.25f * std::sin(t * 1.3f + a_ray.phase * 0.7f);
        }
        auto& local = a_ray.node->local;
        local.rotate = RotZ(a_ray.yaw) * RotX(a_ray.tilt) * RotY(a_ray.lean + sway);
        local.scale = std::max(0.1f, a_ray.height * stretch);
    }

    // A smooth wave from 0 (off) to 1 (full) and back, PulseTime seconds each way.
    float PulseWave(float a_time)
    {
        constexpr float pi = 3.14159265f;
        const float     cycle = 2.0f * g_settings.pulseTime;
        return 0.5f - 0.5f * std::cos(2.0f * pi * std::fmod(a_time, cycle) / cycle);
    }

    // Glow brightness for time a_time: a smooth fade from off to full and back.
    float PulseBrightness(float a_time)
    {
        if (!g_settings.seamPulse) {
            return g_settings.seamGlowStrength;
        }
        constexpr float pi = 3.14159265f;
        const float     cycle = 2.0f * g_settings.pulseTime;  // up and back down
        const float     wave = 0.5f - 0.5f * std::cos(2.0f * pi * std::fmod(a_time, cycle) / cycle);
        return g_settings.seamGlowStrength * wave;
    }

    // Recolors every glowing part of a seam model (and lists its materials, for the pulse).
    void ColorSeamModel(RE::NiAVObject* a_model, RE::Color a_color,
        std::vector<GlowMaterial>* a_materials = nullptr, float a_brightness = 1.0f, float a_drift = 0.0f)
    {
        RE::BSVisit::TraverseScenegraphGeometries(a_model, [&](RE::BSGeometry* a_geometry) {
            auto* property = a_geometry->GetGeometryRuntimeData().shaderProperty.get();
            auto* shader = property ? netimmerse_cast<RE::BSEffectShaderProperty*>(property) : nullptr;
            if (shader && shader->material) {
                auto* material = static_cast<RE::BSEffectShaderMaterial*>(shader->material);
                material->baseColor.red = a_color.red / 255.0f;
                material->baseColor.green = a_color.green / 255.0f;
                material->baseColor.blue = a_color.blue / 255.0f;
                material->baseColor.alpha = 1.0f;
                material->baseColorScale = PulseBrightness(SecondsNow()) * a_brightness;
                if (a_materials) {
                    a_materials->push_back({ material, a_brightness, a_drift });
                }
            }
            return RE::BSVisit::BSVisitControl::kContinue;
        });
    }

    // ---- Seam height per chest model ----
    std::string GetModelPath(RE::TESObjectREFR* a_chest)
    {
        auto* base = a_chest ? a_chest->GetBaseObject() : nullptr;
        auto* container = base ? base->As<RE::TESObjectCONT>() : nullptr;
        const char* model = container ? container->GetModel() : nullptr;
        if (!model || !*model) {
            return {};
        }
        std::string path = ToLower(model);
        std::replace(path.begin(), path.end(), '/', '\\');
        if (path.rfind("meshes\\", 0) == 0) {
            path = path.substr(7);
        }
        return path;
    }

    // Looks for the lid in the chest's model. Its hinge sits at the seam.
    // Returns the seam height (0..1), or NAN if no usable lid was found.
    std::unordered_map<std::string, float> g_detectedSeams;  // main thread only

    float DetectLidSeam(const std::string& a_model, RE::NiAVObject* a_root, float a_minZ, float a_maxZ)
    {
        if (auto it = g_detectedSeams.find(a_model); it != g_detectedSeams.end()) {
            return it->second;
        }
        float       result = NAN;
        std::string lidName;
        if (a_root && a_maxZ > a_minZ) {
            const auto&   rootWorld = a_root->world;
            const auto    toLocal = rootWorld.rotate.Transpose();
            const float   scale = rootWorld.scale > 0.0f ? rootWorld.scale : 1.0f;
            RE::BSVisit::TraverseScenegraphObjects(a_root, [&](RE::NiAVObject* a_object) {
                if (!a_object || a_object == a_root || a_object->name.empty()) {
                    return RE::BSVisit::BSVisitControl::kContinue;
                }
                const std::string name = ToLower(a_object->name.c_str());
                if (name.find("lid") == std::string::npos || name.find("chestglow") != std::string::npos) {
                    return RE::BSVisit::BSVisitControl::kContinue;
                }
                const auto  local = toLocal * (a_object->world.translate - rootWorld.translate);
                const float fraction = (local.z / scale - a_minZ) / (a_maxZ - a_minZ);
                if (fraction > 0.2f && fraction < 0.98f) {
                    result = fraction;
                    lidName = a_object->name.c_str();
                    return RE::BSVisit::BSVisitControl::kStop;
                }
                return RE::BSVisit::BSVisitControl::kContinue;
            });
        }
        g_detectedSeams[a_model] = result;
        Log("Seam for " + (a_model.empty() ? std::string("(unknown model)") : a_model) + ": " +
            (std::isnan(result) ? std::string("no lid found") : ("lid '" + lidName + "' at " + std::to_string(result))));
        return result;
    }

    enum class SeamSource
    {
        kYours,
        kLid,
        kDefault
    };

    float SeamHeightFor(RE::TESObjectREFR* a_chest, RE::NiAVObject* a_root, float a_minZ, float a_maxZ,
        SeamSource* a_source = nullptr)
    {
        const std::string model = GetModelPath(a_chest);
        if (!model.empty()) {
            std::scoped_lock guard(g_seamTableLock);
            if (auto it = g_modelSeamHeights.find(model); it != g_modelSeamHeights.end()) {
                if (a_source) *a_source = SeamSource::kYours;
                return it->second;
            }
        }
        if (g_settings.autoDetectSeam) {
            const float detected = DetectLidSeam(model, a_root, a_minZ, a_maxZ);
            if (!std::isnan(detected)) {
                if (a_source) *a_source = SeamSource::kLid;
                return detected;
            }
        }
        if (a_source) *a_source = SeamSource::kDefault;
        return g_settings.seamHeight;
    }

    Shape AutoShape(RE::TESObjectREFR* a_chest, float a_width, float a_depth);

    // What the menu shows about the chest you last pointed at.
    struct LookedAtChest
    {
        Shape       autoShape = Shape::kBox;  // what "Auto" means for this model
        bool        valid = false;
        std::string name;
        std::string model;
        float       detected = NAN;
        float       inUse = 0.0f;
        SeamSource  source = SeamSource::kDefault;
    };
    std::mutex    g_lookedAtLock;
    LookedAtChest g_lookedAt;

    void RememberLookedAt(RE::TESObjectREFR* a_chest)
    {
        g_nearbyContainers.insert(a_chest->GetFormID());  // the scan will keep it glowing correctly
        auto* base = a_chest->GetBaseObject();
        auto* root = a_chest->Get3D();
        if (!base || !root) {
            return;
        }
        const auto& bounds = base->boundData;
        LookedAtChest info;
        info.valid = true;
        info.name = a_chest->GetName() ? a_chest->GetName() : "";
        info.model = GetModelPath(a_chest);
        info.detected = DetectLidSeam(info.model, root, bounds.boundMin.z, bounds.boundMax.z);
        info.inUse = SeamHeightFor(a_chest, root, bounds.boundMin.z, bounds.boundMax.z, &info.source);
        info.autoShape = AutoShape(a_chest, bounds.boundMax.x - bounds.boundMin.x, bounds.boundMax.y - bounds.boundMin.y);
        std::scoped_lock guard(g_lookedAtLock);
        g_lookedAt = info;
    }

    // The glow shape a container gets on "Auto": round for barrels, urns and sacks,
    // a front frame for cabinets and dressers, a box line for chests.
    Shape AutoShape(RE::TESObjectREFR* a_chest, float a_width, float a_depth)
    {
        const std::string model = GetModelPath(a_chest);
        auto has = [&](std::initializer_list<const char*> a_words) {
            for (auto* word : a_words) {
                if (model.find(word) != std::string::npos) {
                    return true;
                }
            }
            return false;
        };
        if (has({ "barrel", "urn", "sack", "basket", "keg", "pot", "jar", "bucket", "beehive", "cauldron", "vase" })) {
            return Shape::kRound;
        }
        if (has({ "dresser", "wardrobe", "cupboard", "cabinet", "drawer", "desk", "endtable", "nightstand", "shelf" })) {
            return Shape::kFront;
        }
        if (has({ "chest", "table", "safe", "crate", "box", "satchel", "knapsack", "coffin", "sarcophag" })) {
            return Shape::kBox;
        }
        // Unknown model: a nearly square footprint is probably round.
        // (Not named "small": the Windows headers turn that word into "char".)
        const float shorter = std::min(a_width, a_depth), longer = std::max(a_width, a_depth);
        return longer > 0.0f && shorter / longer > 0.9f ? Shape::kRound : Shape::kBox;
    }

    // Adds the seam glow (and, if turned on, a real light) to a chest. Returns false if
    // the seam model isn't available, so the caller can fall back to the whole-chest glow.
    // a_withSeam = build the seam line and rays/curtains. The real light and the floor glow
    // are added too when they're switched on. Returns false only if the seam was wanted but
    // its models are missing (the caller then uses the whole-chest glow instead).
    bool AddSeamLight(RE::TESObjectREFR* a_chest, int a_tier, Shape a_shape, bool a_withSeam)
    {
        auto* model = a_chest->Get3D();
        auto* root = model ? model->AsNode() : nullptr;
        auto* base = a_chest->GetBaseObject();
        if (!root || !base) {
            return false;
        }

        // Find the seam from the chest's size: centered, at SeamHeight of its height.
        const auto& bounds = base->boundData;
        float minX = bounds.boundMin.x, maxX = bounds.boundMax.x;
        float minY = bounds.boundMin.y, maxY = bounds.boundMax.y;
        float minZ = bounds.boundMin.z, maxZ = bounds.boundMax.z;
        if (maxX <= minX || maxY <= minY || maxZ <= minZ) {
            minX = -30.0f, maxX = 30.0f, minY = -16.0f, maxY = 16.0f, minZ = 0.0f, maxZ = 34.0f;  // unknown: a normal chest
        }
        // The container's full footprint, for the floor glow.
        const float footCenterX = (minX + maxX) * 0.5f, footCenterY = (minY + maxY) * 0.5f;
        const float footSize = std::max(maxX - minX, maxY - minY), floorZ = minZ;

        // Which shape: round band (barrels...), front frame (cabinets...) or box band (chests).
        const Shape shape = a_shape == Shape::kAuto ? AutoShape(a_chest, maxX - minX, maxY - minY) : a_shape;
        const bool  front = shape == Shape::kFront && GetLineTemplate(a_tier);
        const bool  round = !front && shape == Shape::kRound && GetRingTemplate(a_tier);
        auto*       seamTemplate = front ? GetLineTemplate(a_tier) : round ? GetRingTemplate(a_tier) : GetSeamTemplate(a_tier);
        if (a_withSeam && !seamTemplate) {
            return false;
        }
        const std::string modelPath = GetModelPath(a_chest);
        const int         frontSide = FrontSideFor(modelPath);  // which side is the front (0..3)

        // Your size for this chest type: shrinks or grows the outline around its center.
        // (Front frames only change width, so they stay on the front face.)
        {
            const float size = SizeFor(modelPath);
            auto        resize = [size](float& a_low, float& a_high) {
                const float center = (a_low + a_high) * 0.5f, half = (a_high - a_low) * 0.5f * size;
                a_low = center - half;
                a_high = center + half;
            };
            if (round) {
                resize(minX, maxX);
                resize(minY, maxY);
            } else if (!front) {
                resize(minX, maxX);  // width
                const float depth = DepthFor(modelPath, size);
                const float center = (minY + maxY) * 0.5f, half = (maxY - minY) * 0.5f * depth;
                minY = center - half;
                maxY = center + half;
            } else if (frontSide % 2 == 0) {
                resize(minX, maxX);
            } else {
                resize(minY, maxY);
            }
        }

        // 'holder' sits at the seam. The light (if any) goes here.
        auto* holder = RE::NiNode::Create(64);  // room for the glow, the rays (or curtains) and the light
        if (!holder) {
            return false;
        }
        holder->name = "ChestGlowSeam";
        holder->local.translate.x = (minX + maxX) * 0.5f;
        holder->local.translate.y = (minY + maxY) * 0.5f;
        const float topFraction = SeamHeightFor(a_chest, model, minZ, maxZ);
        holder->local.translate.z = minZ + (maxZ - minZ) * topFraction;

        SeamLight entry;
        constexpr float margin = 0.6f;  // sit just outside the chest's surface
        constexpr float pi = 3.14159265f;
        // Front frame: built as if the front faced -Y, then turned to the chosen side.
        const float frontAngle = static_cast<float>(frontSide) * pi * 0.5f;
        const bool  faceAlongX = frontSide % 2 == 0;
        const float faceWidth = (faceAlongX ? (maxX - minX) : (maxY - minY)) + 2.0f * margin;
        const float faceDepth = faceAlongX ? (maxY - minY) : (maxX - minX);
        const float frontY = -(faceDepth * 0.5f + margin);  // the front face, in the front's own frame
        auto        turn = [&](float a_x, float a_y) {        // front's frame -> around the chest's center
            const float c = std::cos(frontAngle), sn = std::sin(frontAngle);
            return std::pair<float, float>{ a_x * c - a_y * sn, a_x * sn + a_y * c };
        };

        // Your position for this chest type (round rings stay as they are).
        // On a front frame, left/right and forward/back follow the frame's side.
        if (!round) {
            const auto offset = OffsetFor(modelPath);
            if (front) {
                const auto [dx, dy] = turn(offset[0], -offset[1]);  // forward = away from the face
                holder->local.translate.x += dx;
                holder->local.translate.y += dy;
            } else {
                holder->local.translate.x += offset[0];
                holder->local.translate.y += offset[1];
            }
            holder->local.translate.z += offset[2];
        }

        if (a_withSeam && front) {
            // A rectangle on the front: top and bottom lines stretched to the width,
            // left and right lines turned upright and stretched to the frame's height.
            float heightFraction = FrameHeightFor(modelPath);
            if (std::isnan(heightFraction)) {  // not set: from the top down to the frame bottom
                heightFraction = topFraction - std::min(FrameBottomFor(modelPath), topFraction - 0.02f);
            }
            const float frameHeight = std::max(2.0f, heightFraction * (maxZ - minZ));
            const float width = faceWidth;
            RE::NiMatrix3 across;
            across.entry[0][0] = width;
            RE::NiMatrix3 upright;
            upright.entry[2][2] = frameHeight;
            upright = upright * RotY(pi * 0.5f);
            auto addLine = [&](float a_x, float a_z, const RE::NiMatrix3& a_rotate) {
                auto* node = RE::NiNode::Create(1);
                auto* line = CloneModel(seamTemplate);
                if (!node || !line) {
                    return;
                }
                node->name = "ChestGlowFrameLine";
                const auto [x, y] = turn(a_x, frontY);
                node->local.translate = { x, y, a_z };
                node->local.rotate = RotZ(frontAngle) * a_rotate;
                ColorSeamModel(line, g_settings.tiers[a_tier].color, &entry.materials);
                node->AttachChild(line, true);
                holder->AttachChild(node, true);
            };
            addLine(0.0f, 0.0f, across);                                // top
            addLine(0.0f, -frameHeight, across);                       // bottom
            addLine(-width * 0.5f, -frameHeight * 0.5f, upright);      // left
            addLine(width * 0.5f, -frameHeight * 0.5f, upright);       // right
        }

        // 'stretch' stretches the 1x1 seam model to the chest's width and depth
        // (heights stay in normal units, so the glow line keeps the same thickness).
        const bool band = a_withSeam && !front;
        auto*      stretch = band ? RE::NiNode::Create(1) : nullptr;
        auto*      glow = band ? CloneModel(seamTemplate) : nullptr;
        if (stretch && glow) {
            stretch->name = "ChestGlowSeamStretch";
            stretch->local.rotate.entry[0][0] = (maxX - minX) + 2.0f * margin;
            stretch->local.rotate.entry[1][1] = (maxY - minY) + 2.0f * margin;
            stretch->local.rotate.entry[2][2] = 1.0f;
            ColorSeamModel(glow, g_settings.tiers[a_tier].color, &entry.materials);
            stretch->AttachChild(glow, true);
            holder->AttachChild(stretch, true);
        }

        // Light rays: separate copies placed around the glow, so each can move on its own.
        const bool aurora = g_settings.auroraRays && GetAuroraTemplate(false, a_tier, 0);
        const float spacing = aurora ? 8.0f : 11.0f;  // aurora panels overlap into one curtain
        const int   most = aurora ? 10 : 7;
        if (auto* rayTemplate = a_withSeam ? GetRayTemplate(a_tier) : nullptr) {
            const float     halfX = (maxX - minX) * 0.5f + margin + 0.3f;
            const float     halfY = (maxY - minY) * 0.5f + margin + 0.3f;
            const float     seed = static_cast<float>(a_chest->GetFormID() % 997);

            struct Spot
            {
                float x, y;  // where the ray stands (relative to the seam's center)
                float yaw;   // turns the ray to face outward
                float lean;  // fan-out toward the ends of a side
            };
            std::vector<Spot> spots;

            if (front) {
                // Along the top edge of the front frame, fanning out toward the ends.
                const float half = faceWidth * 0.5f;
                const int   count = std::clamp(static_cast<int>(std::lround(half * 2.0f / spacing)), 2, most);
                for (int i = 0; i < count; ++i) {
                    const float along = -half + (i + 0.5f) * (2.0f * half / count);
                    const auto [x, y] = turn(along, frontY - 0.3f);
                    spots.push_back({ x, y, frontAngle, along / half * 0.35f });
                }
            } else if (round) {
                // Evenly around the ellipse, each ray facing straight out.
                const float around = pi * (halfX + halfY);  // roughly the distance around
                const int   count = std::clamp(static_cast<int>(std::lround(around / spacing)), 6, most * 2);
                for (int i = 0; i < count; ++i) {
                    const float angle = 2.0f * pi * (i + 0.5f) / count;
                    spots.push_back({ halfX * std::cos(angle), halfY * std::sin(angle), angle + pi * 0.5f, 0.0f });
                }
            } else {
                // Along each of the four sides, fanning out toward the ends.
                struct Side
                {
                    float halfLength;  // half the side's length
                    float yaw;         // turns the ray to face outward from this side
                    float offset;      // distance from the center to this side
                };
                const Side sides[4] = { { halfX, 0.0f, halfY }, { halfX, pi, halfY }, { halfY, pi * 0.5f, halfX },
                    { halfY, -pi * 0.5f, halfX } };
                for (const auto& side : sides) {
                    const int count = std::clamp(static_cast<int>(std::lround(side.halfLength * 2.0f / spacing)), 2, most);
                    for (int i = 0; i < count; ++i) {
                        const float along = -side.halfLength + (i + 0.5f) * (2.0f * side.halfLength / count);
                        const float px = along, py = -side.offset;  // "out" is -Y before turning
                        spots.push_back({ px * std::cos(side.yaw) - py * std::sin(side.yaw),
                            px * std::sin(side.yaw) + py * std::cos(side.yaw), side.yaw, along / side.halfLength * 0.35f });
                    }
                }
            }

            // Adds one ray or curtain panel at a spot.
            auto addPanel = [&](const Spot& a_spot, RE::NiNode* a_template, float a_k, bool a_accent) {
                auto* node = RE::NiNode::Create(1);
                auto* panel = CloneModel(a_template);
                if (!node || !panel) {
                    return;
                }
                const float out = a_accent ? 0.6f : 0.0f;  // the accent layer sits a little further out
                node->name = "ChestGlowRay";
                node->local.translate.x = a_spot.x + out * std::sin(a_spot.yaw);
                node->local.translate.y = a_spot.y - out * std::cos(a_spot.yaw);
                node->local.translate.z = a_accent ? g_settings.accentHeight : 0.0f;

                Ray r;
                r.node.reset(node);
                r.yaw = a_spot.yaw;
                r.lean = a_spot.lean;
                if (aurora) {
                    r.tilt = a_accent ? 0.32f : 0.22f;                          // curtains lean only a little
                    r.height = (0.9f + 0.15f * std::cos(seed + a_k * 1.3f)) * (a_accent ? g_settings.accentSize : 1.0f);
                    r.phase = seed * 0.37f + a_k * 1.1f + (a_accent ? 1.7f : 0.0f);
                    r.rate = (0.5f + 0.25f * std::fabs(std::sin(seed + a_k * 1.7f))) * (a_accent ? 0.7f : 1.0f);
                    r.swing = 0.5f;
                } else {
                    r.tilt = 0.35f;                                             // lean away from the container
                    r.height = 0.75f + 0.25f * std::cos(seed + a_k * 2.1f);    // vary heights a bit
                    r.phase = seed * 0.37f + a_k * 2.3f;
                    r.rate = 0.8f + 0.4f * std::fabs(std::sin(seed + a_k * 1.7f));
                }
                PoseRay(r, SecondsNow());

                const RE::Color color = a_accent ? AccentColor(g_settings.tiers[a_tier].color) : g_settings.tiers[a_tier].color;
                const float     brightness = aurora ? (a_accent ? 0.5f : 0.9f) : 1.0f;
                const float     drift = aurora ? (a_accent ? -0.012f : 0.02f) : 0.0f;  // streaks drift; accent the other way
                ColorSeamModel(panel, color, &entry.materials, brightness, drift);
                node->AttachChild(panel, true);
                holder->AttachChild(node, true);
                entry.rays.push_back(std::move(r));
            };

            for (std::size_t i = 0; i < spots.size(); ++i) {
                const float k = static_cast<float>(i);
                if (aurora) {
                    addPanel(spots[i], GetAuroraTemplate(false, a_tier, static_cast<int>(i % 3)), k, false);
                    if (g_settings.auroraAccent) {
                        if (auto* accent = GetAuroraTemplate(true, a_tier, static_cast<int>((i + 1) % 3))) {
                            addPanel(spots[i], accent, k, true);
                        }
                    }
                } else {
                    addPanel(spots[i], rayTemplate, k, false);
                }
            }
        }

        root->AttachChild(holder, true);
        RE::NiUpdateData update{};
        holder->Update(update);

        // Floor glow: a soft pool on the floor, centered under the container.
        if (g_settings.floorGlow) {
            auto* poolTemplate = GetPoolTemplate(a_tier);
            auto* node = poolTemplate ? RE::NiNode::Create(1) : nullptr;
            auto* poolModel = node ? CloneModel(poolTemplate) : nullptr;
            if (node && poolModel) {
                node->name = "ChestGlowFloorPool";
                node->local.translate = { footCenterX - holder->local.translate.x, footCenterY - holder->local.translate.y,
                    floorZ + 0.4f - holder->local.translate.z };  // just above the floor
                node->local.scale = footSize * g_settings.floorGlowSize;
                const float brightness = g_settings.floorGlowStrength / std::max(g_settings.seamGlowStrength, 0.05f);
                ColorSeamModel(poolModel, g_settings.tiers[a_tier].color, &entry.materials, brightness, 0.0f);
                node->AttachChild(poolModel, true);
                holder->AttachChild(node, true);
                node->Update(update);
            }
        }

        RE::NiAVObject* light = nullptr;
        if (g_settings.lightSurroundings && g_lightForms[a_tier]) {
            // The light sits on its own node so it can be raised toward the walls.
            auto* lightNode = RE::NiNode::Create(1);
            if (lightNode) {
                lightNode->name = "ChestGlowLight";
                lightNode->local.translate.z = g_settings.lightHeight;
                holder->AttachChild(lightNode, true);
                lightNode->Update(update);
            }
            light = GenDynamicLight(g_lightForms[a_tier], a_chest, lightNode ? lightNode : holder);
            holder->Update(update);
            if (!light && g_settings.detailedLog) {
                Log("The game didn't create the floor/wall light for this chest (it may be at its limit of lights).");
            }
        }

        entry.node.reset(holder);
        entry.light.reset(light);
        entry.root = model;
        entry.tier = a_tier;
        g_seamLights[a_chest->GetFormID()] = std::move(entry);
        return true;
    }

    // ---- Animation: runs about 30 times a second on the game's main thread ----
    void AnimateSeams()
    {
        if (g_seamLights.empty()) {
            return;
        }
        if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) {
            return;  // menus open: hold still
        }
        const float time = SecondsNow();
        const float brightness = PulseBrightness(time);
        const bool  dance = g_settings.raysDance && g_settings.danceAmount > 0.0f;
        RE::NiUpdateData update{};

        for (auto& [id, entry] : g_seamLights) {
            if (!entry.node || !entry.node->parent) {
                continue;  // its chest model went away; the scan will tidy it up
            }
            if (entry.light && g_settings.lightPulse) {
                if (auto* light = netimmerse_cast<RE::NiLight*>(entry.light.get())) {
                    light->GetLightRuntimeData().fade = g_settings.lightBrightness * std::max(0.03f, PulseWave(time));
                }
            }
            for (auto& glow : entry.materials) {
                glow.material->baseColorScale = brightness * glow.brightness;
                if (dance && glow.drift != 0.0f) {
                    // Slide the aurora streaks sideways (the texture wraps around).
                    const float offset = std::fmod(time * g_settings.danceSpeed * glow.drift, 1.0f);
                    glow.material->texCoordOffset[0].x = offset;
                    glow.material->texCoordOffset[1].x = offset;
                }
            }
            if (dance) {
                for (auto& ray : entry.rays) {
                    PoseRay(ray, time);
                    ray.node->Update(update);
                }
            }
        }
    }

    std::atomic<bool> g_animateQueued{ false };

    void StartAnimator()
    {
        std::thread([]() {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(33));
                if (!g_settings.seamPulse && !g_settings.raysDance && !(g_settings.lightPulse && g_settings.lightSurroundings)) {
                    continue;
                }
                if (g_animateQueued.exchange(true)) {
                    continue;  // the last one hasn't run yet
                }
                if (auto* tasks = SKSE::GetTaskInterface()) {
                    tasks->AddTask([]() {
                        g_animateQueued = false;
                        AnimateSeams();
                    });
                } else {
                    g_animateQueued = false;
                }
            }
        }).detach();
    }

    // Merchants' hidden stock chests (often under the floor or inside other furniture).
    std::unordered_set<RE::FormID> g_merchantChests;

    void FindMerchantChests()
    {
        if (auto* dataHandler = RE::TESDataHandler::GetSingleton()) {
            for (auto* faction : dataHandler->GetFormArray<RE::TESFaction>()) {
                if (faction && faction->vendorData.merchantContainer) {
                    g_merchantChests.insert(faction->vendorData.merchantContainer->GetFormID());
                }
            }
        }
        Log("Skipping " + std::to_string(g_merchantChests.size()) + " merchant stock chest(s).");
    }

    bool IsChest(RE::TESObjectREFR* a_ref)
    {
        if (!a_ref || a_ref->IsDisabled() || a_ref->IsMarkedForDeletion()) {
            return false;
        }
        if (g_merchantChests.contains(a_ref->GetFormID())) {
            return false;  // a merchant's hidden stock
        }
        auto* base = a_ref->GetBaseObject();
        return base && base->Is(RE::FormType::Container);
    }

    // Removes any of OUR glows from this chest (never touches other mods' effects).
    void RemoveGlow(RE::TESObjectREFR* a_chest)
    {
        if (a_chest) {
            RemoveSeamLight(a_chest->GetFormID());
        }
        auto* processLists = RE::ProcessLists::GetSingleton();
        if (!processLists) {
            return;
        }
        processLists->ForEachShaderEffect([&](auto&& a_effect) {
            RE::ShaderReferenceEffect* effect = nullptr;
            if constexpr (std::is_pointer_v<std::remove_cvref_t<decltype(a_effect)>>) {
                effect = a_effect;
            } else {
                effect = &a_effect;
            }
            if (effect && IsOurShader(effect->effectData)) {
                auto target = effect->target.get();
                if (target && target.get() == a_chest) {
                    effect->finished = true;
                }
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });
    }

    void DebugLog(const std::string& a_text)
    {
        if (g_settings.detailedLog) {
            Log(a_text);
        }
    }

    std::string Describe(RE::TESObjectREFR* a_chest)
    {
        char id[16];
        std::snprintf(id, sizeof(id), "%08X", a_chest->GetFormID());
        const char* name = a_chest->GetName();
        return std::string("'") + (name && *name ? name : "(no name)") + "' [" + id + "]";
    }

    // Which glow tier a chest should have right now (NO_TIER = none).
    int DesiredTier(const ChestReport& a_report)
    {
        return g_settings.enabled ? a_report.tier : NO_TIER;
    }

    Shape ShapeFor(RE::TESObjectREFR* a_chest)
    {
        const std::string model = GetModelPath(a_chest);
        std::scoped_lock  guard(g_seamTableLock);
        auto              it = g_modelShapes.find(model);
        return it != g_modelShapes.end() ? it->second : Shape::kAuto;
    }

    // Like DesiredTier, but no glow for chest types you switched off.
    int WantedTier(RE::TESObjectREFR* a_chest, const ChestReport& a_report)
    {
        return ShapeFor(a_chest) == Shape::kOff ? NO_TIER : DesiredTier(a_report);
    }

    // Puts the right glow on a chest (or none).
    void SetGlow(RE::TESObjectREFR* a_chest, int a_tier, const ChestReport& a_report)
    {
        RemoveGlow(a_chest);
        const Shape shape = ShapeFor(a_chest);
        if (a_tier < TIER_COUNT && shape != Shape::kOff) {
            const bool seam = g_settings.seamLight && shape != Shape::kWhole;
            const bool whole = g_settings.wholeGlow || shape == Shape::kWhole;
            const bool extras = g_settings.lightSurroundings || g_settings.floorGlow;
            bool       seamBuilt = true;
            if (seam || extras) {
                seamBuilt = AddSeamLight(a_chest, a_tier, shape, seam);
            }
            if (whole || !seamBuilt) {
                PlayShader(a_chest, g_shaders[a_tier], -1.0f);  // -1 = glow until we remove it
            }
            if (g_settings.showConsoleMessages) {
                RE::ConsoleLog::GetSingleton()->Print("[ChestGlow] %s chest '%s' because of '%s' (%d gold)",
                    TierName(a_tier), a_report.chestName.c_str(), a_report.weaponName.c_str(), a_report.weaponValue);
            }
        }
    }

    void RememberReport(const ChestReport& a_report)
    {
        if (a_report.weaponsFound > 0) {
            std::scoped_lock guard(g_reportLock);
            g_lastReport = a_report;
            g_hasReport = true;
        }
    }

    void LogCheck(RE::TESObjectREFR* a_chest, const ChestReport& a_report, const char* a_source)
    {
        if (!g_settings.detailedLog) {
            return;
        }
        std::string line = std::string("[") + a_source + "] " + Describe(a_chest) + ": " +
                           std::to_string(a_report.weaponsFound) + " weapon(s)";
        if (a_report.weaponsFound > 0) {
            line += ", best '" + a_report.weaponName + "' (" + std::to_string(a_report.weaponValue) + " gold)";
        }
        line += std::string(" -> ") + TierName(DesiredTier(a_report));
        Log(line);
    }

    // Checks one chest right now and sets its glow. Main thread only.
    void UpdateChest(RE::TESObjectREFR* a_chest, const char* a_source)
    {
        if (!ShadersReady() || !IsChest(a_chest)) {
            return;
        }
        if (!a_chest->Is3DLoaded()) {
            RemoveGlow(a_chest);
            return;  // not visible yet; the nearby scan will catch it once it is
        }

        g_nearbyContainers.insert(a_chest->GetFormID());  // keep checking it from now on

        const ChestReport report = CheckChest(a_chest);
        LogCheck(a_chest, report, a_source);
        RememberReport(report);
        SetGlow(a_chest, WantedTier(a_chest, report), report);
    }

    // Run the check a moment later, on the game's main thread (the safe way).
    void QueueUpdate(RE::FormID a_chestID, const char* a_source)
    {
        if (a_chestID == 0) {
            return;
        }
        if (auto* tasks = SKSE::GetTaskInterface()) {
            tasks->AddTask([a_chestID, a_source]() {
                UpdateChest(RE::TESForm::LookupByID<RE::TESObjectREFR>(a_chestID), a_source);
            });
        }
    }

    // ---------------------------------------------------------------
    //  The nearby scan: every few seconds, look at the containers around
    //  you and fix any glow that is missing or wrong. This is the safety net
    //  for chests the game doesn't tell us about.
    // ---------------------------------------------------------------

    // Which of our glows each object has right now, read from the game's list of active effects.
    std::unordered_map<RE::TESObjectREFR*, int> FindCurrentGlows()
    {
        std::unordered_map<RE::TESObjectREFR*, int> result;
        auto*                                       processLists = RE::ProcessLists::GetSingleton();
        if (!processLists) {
            return result;
        }
        processLists->ForEachShaderEffect([&](auto&& a_effect) {
            RE::ShaderReferenceEffect* effect = nullptr;
            if constexpr (std::is_pointer_v<std::remove_cvref_t<decltype(a_effect)>>) {
                effect = a_effect;
            } else {
                effect = &a_effect;
            }
            if (effect && !effect->finished) {
                for (int i = 0; i < TIER_COUNT; ++i) {
                    if (effect->effectData == g_shaders[i]) {
                        if (auto target = effect->target.get()) {
                            result[target.get()] = i;
                        }
                        break;
                    }
                }
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });

        // Seam lights (dropping any whose chest model went away).
        std::vector<RE::FormID> stale;
        for (auto& [id, entry] : g_seamLights) {
            auto* chest = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
            if (chest && SeamLightValid(chest, entry)) {
                result[chest] = entry.tier;
            } else {
                stale.push_back(id);
            }
        }
        for (auto id : stale) {
            RemoveSeamLight(id);
        }
        return result;
    }


    // Scanning only runs once a save is fully loaded, and pauses during loading screens.
    std::atomic<bool> g_inWorld{ false };
    std::atomic<int>  g_scansToSkip{ 0 };     // wait a few seconds after loading before scanning
    std::atomic<bool> g_logNextScan{ false };  // log the first scan after each load step by step

    // a_force = re-apply every glow (used after changing colors in the menu).
    void ScanNearby(bool a_force)
    {
        if (!ShadersReady() || !g_inWorld) {
            return;
        }
        if (auto* ui = RE::UI::GetSingleton(); !ui || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
            return;  // loading screen
        }
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!player || !player->GetParentCell()) {
            return;
        }

        const bool logSteps = g_settings.detailedLog && g_logNextScan.exchange(false);

        // Which known containers are close enough and visible.
        const auto  playerPos = player->GetPosition();
        const float maxDistSq = g_settings.scanRadius * g_settings.scanRadius;
        std::vector<RE::TESObjectREFR*> nearby;
        for (auto id : g_nearbyContainers) {
            auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
            if (!ref || playerPos.GetSquaredDistance(ref->GetPosition()) > maxDistSq) {
                continue;
            }
            if (IsChest(ref) && ref->Is3DLoaded()) {
                nearby.push_back(ref);
            }
        }
        if (logSteps) {
            Log("First scan after loading: " + std::to_string(g_nearbyContainers.size()) + " container(s) in the loaded area, " +
                std::to_string(nearby.size()) + " close enough to check.");
        }

        const auto current = FindCurrentGlows();
        for (auto* chest : nearby) {
            if (logSteps) {
                Log("  checking " + Describe(chest));
            }
            const ChestReport report = CheckChest(chest);
            const int         want = WantedTier(chest, report);
            const auto        it = current.find(chest);
            const int         have = it != current.end() ? it->second : NO_TIER;

            if (a_force || want != have) {
                if (!a_force) {
                    // The scan had to fix this one, so the game's own signal missed it.
                    LogCheck(chest, report, "scan fix");
                }
                RememberReport(report);
                SetGlow(chest, want, report);
            }
        }
        if (logSteps) {
            Log("First scan finished.");
        }
    }

    std::atomic<bool> g_scanQueued{ false };

    void QueueScan(bool a_force)
    {
        if (!a_force && g_scanQueued.exchange(true)) {
            return;  // one is already waiting
        }
        if (auto* tasks = SKSE::GetTaskInterface()) {
            tasks->AddTask([a_force]() {
                if (!a_force) {
                    g_scanQueued = false;
                }
                ScanNearby(a_force);
            });
        } else if (!a_force) {
            g_scanQueued = false;
        }
    }

    // A small background timer that asks for a scan every few seconds.
    void StartScanner()
    {
        std::thread([]() {
            float waited = 0.0f;  // seconds spent waiting for the "save loaded" signal
            for (;;) {
                const auto ms = std::max(500, static_cast<int>(g_settings.scanInterval * 1000.0f));
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                if (!g_inWorld) {
                    // Normally the "save loaded" signal switches scanning on. If it never comes,
                    // switch on anyway after a while (the scan itself skips menus and loading screens).
                    waited += ms / 1000.0f;
                    if (waited >= 10.0f) {
                        Log("No 'save loaded' signal received; starting the nearby scan anyway.");
                        g_logNextScan = true;
                        g_inWorld = true;
                    }
                    continue;
                }
                waited = 0.0f;
                if (g_scansToSkip > 0) {
                    --g_scansToSkip;
                    continue;
                }
                QueueScan(false);
            }
        }).detach();
        Log("Nearby scan started.");
    }

    // Re-applies the colors/brightness and re-checks every nearby chest. Used by the menu.
    void QueueRefreshAll()
    {
        if (auto* tasks = SKSE::GetTaskInterface()) {
            tasks->AddTask([]() {
                for (int i = 0; i < TIER_COUNT; ++i) {
                    ApplyLook(g_shaders[i], g_settings.tiers[i].color);
                    ApplyLightLook(g_lightForms[i], g_settings.tiers[i].color);
                }
                ScanNearby(true);
            });
        }
    }

    // ---------------------------------------------------------------
    //  Listening to game events
    // ---------------------------------------------------------------

    // Fires when an object's 3D model loads or unloads, e.g. you walk into a room with a chest.
    class ObjectLoadedListener : public RE::BSTEventSink<RE::TESObjectLoadedEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::TESObjectLoadedEvent* a_event,
            RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override
        {
            if (!a_event) {
                return RE::BSEventNotifyControl::kContinue;
            }
            if (a_event->loaded) {
                QueueUpdate(a_event->formID, "came into view");
            }
            return RE::BSEventNotifyControl::kContinue;
        }
    };

    // Fires when items move between containers, e.g. you take a sword out of a chest.
    class ContainerChangedListener : public RE::BSTEventSink<RE::TESContainerChangedEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::TESContainerChangedEvent* a_event,
            RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
        {
            if (a_event) {
                QueueUpdate(a_event->oldContainer, "items moved");
                QueueUpdate(a_event->newContainer, "items moved");
            }
            return RE::BSEventNotifyControl::kContinue;
        }
    };

    // Fires for each object when the area around it loads or unloads.
    // We use it to keep a list of the containers around you.
    class CellAttachListener : public RE::BSTEventSink<RE::TESCellAttachDetachEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::TESCellAttachDetachEvent* a_event,
            RE::BSTEventSource<RE::TESCellAttachDetachEvent>*) override
        {
            if (!a_event || !a_event->reference) {
                return RE::BSEventNotifyControl::kContinue;
            }
            RE::TESObjectREFR* ref = &*a_event->reference;
            auto*              base = ref->GetBaseObject();
            if (!base || !base->Is(RE::FormType::Container)) {
                return RE::BSEventNotifyControl::kContinue;
            }
            const auto id = ref->GetFormID();
            const bool attached = a_event->attached != 0;
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([id, attached]() {
                    if (attached) {
                        g_nearbyContainers.insert(id);
                    } else {
                        g_nearbyContainers.erase(id);
                        RemoveSeamLight(id);
                    }
                });
            }
            return RE::BSEventNotifyControl::kContinue;
        }
    };

    // Fires when something is activated, e.g. you open a chest.
    // Fires when your crosshair moves onto something. We remember the last container,
    // so the menu can show and adjust that chest model's seam height.
    class CrosshairListener : public RE::BSTEventSink<SKSE::CrosshairRefEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const SKSE::CrosshairRefEvent* a_event,
            RE::BSTEventSource<SKSE::CrosshairRefEvent>*) override
        {
            if (!a_event || !a_event->crosshairRef) {
                return RE::BSEventNotifyControl::kContinue;
            }
            auto* base = a_event->crosshairRef->GetBaseObject();
            if (base && base->Is(RE::FormType::Container)) {
                const auto id = a_event->crosshairRef->GetFormID();
                if (auto* tasks = SKSE::GetTaskInterface()) {
                    tasks->AddTask([id]() {
                        if (auto* chest = RE::TESForm::LookupByID<RE::TESObjectREFR>(id); chest && chest->Is3DLoaded()) {
                            RememberLookedAt(chest);
                        }
                    });
                }
            }
            return RE::BSEventNotifyControl::kContinue;
        }
    };
    CrosshairListener g_crosshairListener;

    // ------------------------------------------------------------------
    // Test room: one of every container model, each holding one sword.
    // ------------------------------------------------------------------
    std::mutex               g_testRoomLock;
    std::vector<RE::FormID>  g_testRoom;         // containers we placed (kept in the save)
    std::string              g_testRoomMessage;  // shown in the menu

    void SetTestRoomMessage(const std::string& a_text)
    {
        std::scoped_lock guard(g_testRoomLock);
        g_testRoomMessage = a_text;
    }

    void ClearTestRoomNow()
    {
        std::vector<RE::FormID> ids;
        {
            std::scoped_lock guard(g_testRoomLock);
            ids.swap(g_testRoom);
        }
        int removed = 0;
        for (auto id : ids) {
            g_nearbyContainers.erase(id);
            auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
            if (!ref) {
                continue;
            }
            RemoveGlow(ref);
            ref->Disable();
            ref->SetDelete(true);
            ++removed;
        }
        Log("Test room: removed " + std::to_string(removed) + " container(s).");
        SetTestRoomMessage("Removed " + std::to_string(removed) + " test container(s).");
    }

    void BuildTestRoomNow()
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* data = RE::TESDataHandler::GetSingleton();
        if (!player || !data || !player->GetParentCell()) {
            SetTestRoomMessage("Load a save first.");
            return;
        }
        ClearTestRoomNow();  // never stack two rooms

        // The sword that goes in every container: Iron Sword, or any weapon if that's missing.
        RE::TESObjectWEAP* sword = RE::TESForm::LookupByID<RE::TESObjectWEAP>(0x00012EB7);
        if (!sword) {
            for (auto* weapon : data->GetFormArray<RE::TESObjectWEAP>()) {
                if (weapon && weapon->GetPlayable()) {
                    sword = weapon;
                    break;
                }
            }
        }
        if (!sword) {
            SetTestRoomMessage("No sword found to put in the containers.");
            return;
        }

        // One container per model (many containers share the same model).
        std::map<std::string, RE::TESObjectCONT*> byModel;  // sorted by model path, so similar ones sit together
        for (auto* container : data->GetFormArray<RE::TESObjectCONT>()) {
            const char* model = container ? container->GetModel() : nullptr;
            if (!model || !*model) {
                continue;
            }
            std::string key = ToLower(model);
            std::replace(key.begin(), key.end(), '/', '\\');
            if (key.find("marker") != std::string::npos) {
                continue;  // invisible editor markers
            }
            byModel.emplace(key, container);
        }

        // Lay them out in a grid in front of the player, facing the player.
        constexpr int   columns = 8;
        constexpr float spacing = 220.0f;
        constexpr float firstRow = 250.0f;
        const float     angle = player->GetAngleZ();
        const RE::NiPoint3 forward{ std::sin(angle), std::cos(angle), 0.0f };
        const RE::NiPoint3 right{ std::cos(angle), -std::sin(angle), 0.0f };
        const RE::NiPoint3 origin = player->GetPosition();

        std::vector<RE::FormID> placed;
        int                     index = 0;
        for (auto& [model, container] : byModel) {
            const int   row = index / columns;
            const float column = static_cast<float>(index % columns) - (columns - 1) * 0.5f;
            ++index;

            auto ref = player->PlaceObjectAtMe(container, false);
            if (!ref) {
                continue;
            }
            ref->SetPosition(origin + forward * (firstRow + row * spacing) + right * (column * spacing));
            ref->SetAngle(RE::NiPoint3{ 0.0f, 0.0f, angle + RE::NI_PI });

            // Empty it, then put in exactly one sword.
            ref->InitInventoryIfRequired();
            for (auto& [object, entry] : ref->GetInventory()) {
                if (object && entry.first > 0) {
                    ref->RemoveItem(object, entry.first, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
                }
            }
            ref->AddObjectToContainer(sword, nullptr, 1, nullptr);

            placed.push_back(ref->GetFormID());
            g_nearbyContainers.insert(ref->GetFormID());
            Log("Test room #" + std::to_string(index) + ": " + model);
        }
        {
            std::scoped_lock guard(g_testRoomLock);
            g_testRoom = placed;
        }
        Log("Test room: placed " + std::to_string(placed.size()) + " container(s).");
        SetTestRoomMessage("Placed " + std::to_string(placed.size()) + " containers in front of you, each with one " +
                           (sword->GetName() ? sword->GetName() : "sword") + ".");
        QueueRefreshAll();
    }

    void QueueTestRoom(bool a_build)
    {
        if (auto* tasks = SKSE::GetTaskInterface()) {
            tasks->AddTask([a_build]() { a_build ? BuildTestRoomNow() : ClearTestRoomNow(); });
        }
    }

    // The list of placed test containers is kept in the SKSE co-save, so "Remove" works after reloading.
    constexpr std::uint32_t TEST_ROOM_RECORD = 'TRUM';

    void OnGameSaved(SKSE::SerializationInterface* a_intfc)
    {
        std::vector<RE::FormID> ids;
        {
            std::scoped_lock guard(g_testRoomLock);
            ids = g_testRoom;
        }
        if (!a_intfc->OpenRecord(TEST_ROOM_RECORD, 1)) {
            return;
        }
        const auto count = static_cast<std::uint32_t>(ids.size());
        a_intfc->WriteRecordData(count);
        for (auto id : ids) {
            a_intfc->WriteRecordData(id);
        }
    }

    void OnGameLoaded(SKSE::SerializationInterface* a_intfc)
    {
        std::vector<RE::FormID> ids;
        std::uint32_t           type = 0, version = 0, length = 0;
        while (a_intfc->GetNextRecordInfo(type, version, length)) {
            if (type != TEST_ROOM_RECORD) {
                continue;
            }
            std::uint32_t count = 0;
            a_intfc->ReadRecordData(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                RE::FormID oldID = 0, newID = 0;
                if (a_intfc->ReadRecordData(oldID) && a_intfc->ResolveFormID(oldID, newID)) {
                    ids.push_back(newID);
                }
            }
        }
        std::scoped_lock guard(g_testRoomLock);
        g_testRoom = ids;
        g_testRoomMessage.clear();
    }

    void OnGameReverted(SKSE::SerializationInterface*)
    {
        std::scoped_lock guard(g_testRoomLock);
        g_testRoom.clear();
        g_testRoomMessage.clear();
    }

    class ActivateListener : public RE::BSTEventSink<RE::TESActivateEvent>
    {
    public:
        RE::BSEventNotifyControl ProcessEvent(const RE::TESActivateEvent* a_event,
            RE::BSTEventSource<RE::TESActivateEvent>*) override
        {
            if (a_event && a_event->objectActivated) {
                QueueUpdate(a_event->objectActivated->GetFormID(), "opened");
            }
            return RE::BSEventNotifyControl::kContinue;
        }
    };

    ObjectLoadedListener     g_objectLoadedListener;
    ContainerChangedListener g_containerChangedListener;
    ActivateListener         g_activateListener;
    CellAttachListener       g_cellAttachListener;

    // ---------------------------------------------------------------
    //  In-game settings page (only if SKSE Menu Framework is installed)
    //
    //  SKSE Menu Framework shares the functions it uses to draw menus.
    //  We look them up by name, so there is nothing extra to build or link.
    // ---------------------------------------------------------------
    namespace Menu
    {
        struct Vec2
        {
            float x, y;
        };
        struct Vec4
        {
            float x, y, z, w;
        };

        REX::W32::HMODULE g_framework = nullptr;

        template <class T>
        T Find(const char* a_name)
        {
            return g_framework ? reinterpret_cast<T>(REX::W32::GetProcAddress(g_framework, a_name)) : nullptr;
        }

        // The drawing functions we use.
        using TextV_t = void (*)(const char*, va_list);
        using TextColoredV_t = void (*)(Vec4, const char*, va_list);
        using Button_t = bool (*)(const char*, Vec2);
        using Checkbox_t = bool (*)(const char*, bool*);
        using SliderInt_t = bool (*)(const char*, int*, int, int, const char*, int);
        using InputInt_t = bool (*)(const char*, int*, int, int, int);
        using PushID_t = void (*)(int);
        using PushItemWidth_t = void (*)(float);
        using SliderFloat_t = bool (*)(const char*, float*, float, float, const char*, int);
        using ColorEdit3_t = bool (*)(const char*, float*, int);
        using Void_t = void (*)();
        using SeparatorText_t = void (*)(const char*);
        using SameLine_t = void (*)(float, float);
        using AddSectionItem_t = void (*)(const char*, void (*)());

        TextV_t         g_textWrappedV = nullptr;
        TextColoredV_t  g_textColoredV = nullptr;
        Button_t        g_button = nullptr;
        Checkbox_t      g_checkbox = nullptr;
        SliderInt_t     g_sliderInt = nullptr;
        InputInt_t      g_inputInt = nullptr;
        PushID_t        g_pushID = nullptr;
        Void_t          g_popID = nullptr;
        PushItemWidth_t g_pushItemWidth = nullptr;
        Void_t          g_popItemWidth = nullptr;
        SliderFloat_t   g_sliderFloat = nullptr;
        ColorEdit3_t    g_colorEdit3 = nullptr;
        Void_t          g_spacing = nullptr;
        SeparatorText_t g_separatorText = nullptr;
        SameLine_t      g_sameLine = nullptr;

        void Text(const char* a_fmt, ...)
        {
            va_list args;
            va_start(args, a_fmt);
            g_textWrappedV(a_fmt, args);
            va_end(args);
        }

        void TextColored(Vec4 a_color, const char* a_fmt, ...)
        {
            va_list args;
            va_start(args, a_fmt);
            g_textColoredV(a_color, a_fmt, args);
            va_end(args);
        }

        // Color pickers work with 0-1 numbers; the game uses 0-255.
        bool ColorPicker(const char* a_label, RE::Color& a_color)
        {
            float rgb[3] = { a_color.red / 255.0f, a_color.green / 255.0f, a_color.blue / 255.0f };
            if (!g_colorEdit3(a_label, rgb, 0)) {
                return false;
            }
            a_color = RE::Color(static_cast<std::uint8_t>(std::clamp(rgb[0], 0.0f, 1.0f) * 255.0f + 0.5f),
                static_cast<std::uint8_t>(std::clamp(rgb[1], 0.0f, 1.0f) * 255.0f + 0.5f),
                static_cast<std::uint8_t>(std::clamp(rgb[2], 0.0f, 1.0f) * 255.0f + 0.5f), 255);
            return true;
        }

        std::string g_saveMessage;

        // "This chest type" section: seam height for the chest model you last pointed at.
        bool RenderChestTypeSection()
        {
            LookedAtChest info;
            {
                std::scoped_lock guard(g_lookedAtLock);
                info = g_lookedAt;
            }
            g_separatorText("Seam height for one chest type");
            if (!info.valid || info.model.empty()) {
                Text("Point your crosshair at a chest, then open this menu.");
                return false;
            }
            Text("Chest you last pointed at: %s", info.name.c_str());
            Text("Model: %s", info.model.c_str());
            if (std::isnan(info.detected)) {
                Text("Lid not found in this model.");
            } else {
                Text("Seam found from the lid: %.2f", info.detected);
            }

            bool  changed = false;
            bool  hasOwn = false;
            float height = info.inUse;
            {
                std::scoped_lock guard(g_seamTableLock);
                if (auto it = g_modelSeamHeights.find(info.model); it != g_modelSeamHeights.end()) {
                    hasOwn = true;
                    height = it->second;
                }
            }
            bool useOwn = hasOwn;
            if (g_checkbox("Use my own seam height for this chest type", &useOwn)) {
                std::scoped_lock guard(g_seamTableLock);
                if (useOwn) {
                    g_modelSeamHeights[info.model] = height;
                } else {
                    g_modelSeamHeights.erase(info.model);
                }
                changed = true;
            }
            if (useOwn) {
                if (g_sliderFloat("Seam height for this chest type", &height, 0.0f, 1.0f, "%.2f", 0)) {
                    std::scoped_lock guard(g_seamTableLock);
                    g_modelSeamHeights[info.model] = height;
                    changed = true;
                }
            } else {
                const char* source = info.source == SeamSource::kLid ? "found from the lid" : "the default";
                Text("Using %.2f (%s).", info.inUse, source);
            }
            if (changed) {
                // Show the new height in the info right away.
                std::scoped_lock guard(g_lookedAtLock);
                g_lookedAt.source = useOwn ? SeamSource::kYours : (std::isnan(info.detected) || !g_settings.autoDetectSeam ? SeamSource::kDefault : SeamSource::kLid);
                g_lookedAt.inUse = useOwn ? height : (g_lookedAt.source == SeamSource::kLid ? info.detected : g_settings.seamHeight);
            }
            // Glow shape for this chest type.
            Shape shape = Shape::kAuto;
            {
                std::scoped_lock guard(g_seamTableLock);
                if (auto it = g_modelShapes.find(info.model); it != g_modelShapes.end()) {
                    shape = it->second;
                }
            }
            Text("Glow shape for this chest type: %s", ShapeName(shape));
            const struct
            {
                const char* label;
                Shape       shape;
            } choices[] = { { "Auto", Shape::kAuto }, { "Box line", Shape::kBox }, { "Round line", Shape::kRound },
                { "Front frame", Shape::kFront }, { "Whole glow", Shape::kWhole }, { "No glow", Shape::kOff } };
            for (std::size_t i = 0; i < std::size(choices); ++i) {
                if (i > 0) {
                    g_sameLine(0.0f, -1.0f);
                }
                if (g_button(choices[i].label, { 0.0f, 0.0f })) {
                    std::scoped_lock guard(g_seamTableLock);
                    if (choices[i].shape == Shape::kAuto) {
                        g_modelShapes.erase(info.model);
                    } else {
                        g_modelShapes[info.model] = choices[i].shape;
                    }
                    changed = true;
                }
            }
            // Front frame options.
            const Shape effective = shape == Shape::kAuto ? info.autoShape : shape;
            const bool isRound = effective == Shape::kRound;
            const bool isBox = effective == Shape::kBox || effective == Shape::kFront;
            if (isRound || isBox) {
                float       size = SizeFor(info.model);
                const char* label = isRound ? "Ring size (1 = full outline)" : "Width (1 = full width)";
                if (g_sliderFloat(label, &size, 0.1f, 2.0f, "%.2f", 0)) {
                    std::scoped_lock guard(g_seamTableLock);
                    g_modelSize[info.model] = size;
                    changed = true;
                }
            }
            if (effective == Shape::kBox) {
                float depth = DepthFor(info.model, SizeFor(info.model));
                if (g_sliderFloat("Depth, front to back (1 = full)", &depth, 0.1f, 2.0f, "%.2f", 0)) {
                    std::scoped_lock guard(g_seamTableLock);
                    g_modelDepth[info.model] = depth;
                    changed = true;
                }
            }
            if (effective == Shape::kFront) {
                float height = FrameHeightFor(info.model);
                if (std::isnan(height)) {
                    height = std::max(0.02f, info.inUse - FrameBottomFor(info.model));
                }
                if (g_sliderFloat("Height (share of the model's height)", &height, 0.01f, 1.0f, "%.2f", 0)) {
                    std::scoped_lock guard(g_seamTableLock);
                    g_modelFrameHeight[info.model] = height;
                    changed = true;
                }
            }
            if (isBox) {
                auto        offset = OffsetFor(info.model);
                const char* names[3] = { "Move left / right", "Move forward / back", "Move up / down" };
                for (int axis = 0; axis < 3; ++axis) {
                    if (g_sliderFloat(names[axis], &offset[axis], -50.0f, 50.0f, "%.1f", 0)) {
                        std::scoped_lock guard(g_seamTableLock);
                        g_modelOffset[info.model] = offset;
                        changed = true;
                    }
                }
                if (g_button("Reset position", { 0.0f, 0.0f })) {
                    std::scoped_lock guard(g_seamTableLock);
                    g_modelOffset.erase(info.model);
                    changed = true;
                }
            }
            if (shape == Shape::kAuto) {
                Text("(Auto means: %s)", ShapeName(info.autoShape));
            }
            if (effective == Shape::kFront) {
                Text("Front frame: its top edge is at the seam height, then Height reaches down.");
                const int side = FrontSideFor(info.model);
                Text("The frame is on side %d of 4.", side + 1);
                g_sameLine(0.0f, -1.0f);
                if (g_button("Move frame to the next side", { 0.0f, 0.0f })) {
                    std::scoped_lock guard(g_seamTableLock);
                    const int next = (side + 1) % 4;
                    if (next == 0) {
                        g_modelFrontSide.erase(info.model);
                    } else {
                        g_modelFrontSide[info.model] = next;
                    }
                    changed = true;
                }
            }
            Text("Press Save settings to keep it.");
            return changed;
        }

        void Render()
        {
            bool changed = false;

            g_separatorText("General");
            changed |= g_checkbox("Mod enabled", &g_settings.enabled);
            g_checkbox("Print a console line when a chest glows", &g_settings.showConsoleMessages);
            g_checkbox("Detailed log (for troubleshooting)", &g_settings.detailedLog);
            g_sliderFloat("Scan distance", &g_settings.scanRadius, 500.0f, 10000.0f, "%.0f", 0);

            Text("Each tier is a gold range. 'From' and 'To' are both included. "
                 "If ranges overlap, the better tier wins.");
            for (int i = 0; i < TIER_COUNT; ++i) {
                auto& tier = g_settings.tiers[i];
                g_pushID(i);  // lets each tier reuse the same labels

                const std::string title = std::string(tier.name) + " tier";
                g_separatorText(title.c_str());
                changed |= g_checkbox("Enabled", &tier.enabled);
                g_pushItemWidth(160.0f);
                changed |= g_inputInt("From (gold)", &tier.from, 10, 100, 0);
                g_sameLine(0.0f, 20.0f);
                changed |= g_inputInt("To (gold)", &tier.to, 10, 100, 0);
                g_popItemWidth();
                tier.from = std::max(0, tier.from);
                tier.to = std::max(0, tier.to);
                changed |= ColorPicker("Color", tier.color);
                changed |= g_checkbox("Only enchanted weapons", &tier.mustBeEnchanted);
                if (i == 0) {
                    changed |= g_checkbox("Daedric artifacts are always Legendary", &g_settings.artifactsAreLegendary);
                }
                if (tier.from > tier.to) {
                    TextColored({ 1.0f, 0.6f, 0.2f, 1.0f }, "'From' is bigger than 'To', so nothing can be in this tier.");
                }

                g_popID();
            }

            g_separatorText("Glow style (either, both or neither)");
            changed |= g_checkbox("Seam glow (glowing line with rays)", &g_settings.seamLight);
            changed |= g_checkbox("Whole glow (the whole container glows)", &g_settings.wholeGlow);

            g_separatorText("Seam glow");
            changed |= g_sliderFloat("Seam glow brightness", &g_settings.seamGlowStrength, 0.1f, 10.0f, "%.1f", 0);
            changed |= g_checkbox("Pulse (fade on and off)", &g_settings.seamPulse);
            if (g_settings.seamPulse) {
                g_sliderFloat("Pulse time (seconds from off to full)", &g_settings.pulseTime, 0.5f, 15.0f, "%.1f", 0);
            }
            changed |= g_checkbox("Aurora curtains (untick: classic rays)", &g_settings.auroraRays);
            if (g_settings.auroraRays) {
                changed |= g_checkbox("Aurora accent layer (a second, shifted color)", &g_settings.auroraAccent);
                if (g_settings.auroraAccent) {
                    changed |= g_sliderFloat("Accent layer height (raise / lower)", &g_settings.accentHeight, -40.0f, 80.0f, "%.0f", 0);
                    changed |= g_sliderFloat("Accent layer size (taller / shorter)", &g_settings.accentSize, 0.2f, 3.0f, "%.2f", 0);
                }
            }
            changed |= g_checkbox("Dancing rays", &g_settings.raysDance);
            if (g_settings.raysDance) {
                g_sliderFloat("Dance speed", &g_settings.danceSpeed, 0.1f, 5.0f, "%.1f", 0);
                g_sliderFloat("Dance amount", &g_settings.danceAmount, 0.0f, 3.0f, "%.1f", 0);
            }
            changed |= g_sliderFloat("Default seam height (0 = bottom, 1 = top)", &g_settings.seamHeight, 0.0f, 1.0f, "%.2f", 0);
            changed |= g_checkbox("Find the seam from each chest's lid automatically", &g_settings.autoDetectSeam);
            changed |= RenderChestTypeSection();

            g_separatorText("Light around the container");
            changed |= g_checkbox("Real light (lights walls and floor)", &g_settings.lightSurroundings);
            if (g_settings.lightSurroundings) {
                changed |= g_sliderFloat("Light reach", &g_settings.lightRadius, 30.0f, 1000.0f, "%.0f", 0);
                changed |= g_sliderFloat("Light brightness", &g_settings.lightBrightness, 0.1f, 10.0f, "%.1f", 0);
                changed |= g_sliderFloat("Light height (raise: more walls, less floor)", &g_settings.lightHeight, -60.0f, 200.0f,
                    "%.0f", 0);
                changed |= g_checkbox("Light pulses with the glow", &g_settings.lightPulse);
            }
            changed |= g_checkbox("Floor glow (a soft pool of light on the floor only)", &g_settings.floorGlow);
            if (g_settings.floorGlow) {
                changed |= g_sliderFloat("Floor glow size", &g_settings.floorGlowSize, 0.3f, 5.0f, "%.1f", 0);
                changed |= g_sliderFloat("Floor glow brightness", &g_settings.floorGlowStrength, 0.05f, 5.0f, "%.2f", 0);
            }
            Text("Tip: real light with a raised height = mostly walls; floor glow alone = floor only.");

            g_separatorText("Whole glow");
            changed |= g_sliderFloat("Brightness", &g_settings.glowStrength, 0.0f, 1.0f, "%.2f", 0);
            changed |= g_checkbox("Whole glow pulses", &g_settings.wholePulse);
            if (g_settings.wholePulse) {
                changed |= g_sliderFloat("Pulse speed", &g_settings.pulseSpeed, 0.1f, 5.0f, "%.1f", 0);
            }
            Text("Texture in use: %s", g_textureInUse.c_str());
            Text("(To change the texture, edit GlowTexture in ChestGlow.ini and restart the game.)");

            if (changed) {
                QueueRefreshAll();  // see the result right away on nearby chests
            }

            g_spacing();
            if (g_button("Save settings", { 0.0f, 0.0f })) {
                g_saveMessage = SaveSettings() ? "Saved." : "Could not save. Check ChestGlow.log.";
            }
            g_sameLine(0.0f, -1.0f);
            if (g_button("Re-check nearby chests", { 0.0f, 0.0f })) {
                QueueRefreshAll();
            }
            if (!g_saveMessage.empty()) {
                Text("%s", g_saveMessage.c_str());
            }
            Text("Changes apply right away. Press Save to keep them for next time.");

            g_separatorText("Test room");
            Text("Places one of every container type in a grid in front of you, each with one sword,");
            Text("so you can point at each one and fix its seam. Stand on flat open ground first.");
            if (g_button("Build test room", { 0.0f, 0.0f })) {
                SetTestRoomMessage("Building...");
                QueueTestRoom(true);
            }
            g_sameLine(0.0f, -1.0f);
            if (g_button("Remove test room", { 0.0f, 0.0f })) {
                QueueTestRoom(false);
            }
            {
                std::string message;
                {
                    std::scoped_lock guard(g_testRoomLock);
                    message = g_testRoomMessage;
                }
                if (!message.empty()) {
                    Text("%s", message.c_str());
                }
            }

            g_separatorText("Last chest checked (for testing)");
            ChestReport report;
            bool        has = false;
            {
                std::scoped_lock guard(g_reportLock);
                report = g_lastReport;
                has = g_hasReport;
            }
            if (!has) {
                Text("No chest with weapons checked yet. Walk near one, or add a weapon to one.");
            } else {
                Vec4 color{ 0.7f, 0.7f, 0.7f, 1.0f };
                if (report.tier < TIER_COUNT) {
                    const auto& c = g_settings.tiers[report.tier].color;
                    color = { c.red / 255.0f, c.green / 255.0f, c.blue / 255.0f, 1.0f };
                }
                Text("Chest: %s", report.chestName.c_str());
                TextColored(color, "Result: %s", TierName(report.tier));
                Text("Best weapon inside: %s", report.weaponName.c_str());
                Text("Its value: %d gold  |  Enchanted: %s  |  Daedric artifact: %s", report.weaponValue,
                    report.weaponEnchanted ? "yes" : "no", report.weaponIsArtifact ? "yes" : "no");
            }
        }

        void Register()
        {
            g_framework = REX::W32::GetModuleHandleW(L"SKSEMenuFramework");
            if (!g_framework) {
                Log("SKSE Menu Framework not found, so there is no in-game menu. (Settings still work from ChestGlow.ini.)");
                return;
            }

            g_textWrappedV = Find<TextV_t>("igTextWrappedV");
            g_textColoredV = Find<TextColoredV_t>("igTextColoredV");
            g_button = Find<Button_t>("igButton");
            g_checkbox = Find<Checkbox_t>("igCheckbox");
            g_sliderInt = Find<SliderInt_t>("igSliderInt");
            g_inputInt = Find<InputInt_t>("igInputInt");
            g_pushID = Find<PushID_t>("igPushID_Int");
            g_popID = Find<Void_t>("igPopID");
            g_pushItemWidth = Find<PushItemWidth_t>("igPushItemWidth");
            g_popItemWidth = Find<Void_t>("igPopItemWidth");
            g_sliderFloat = Find<SliderFloat_t>("igSliderFloat");
            g_colorEdit3 = Find<ColorEdit3_t>("igColorEdit3");
            g_spacing = Find<Void_t>("igSpacing");
            g_separatorText = Find<SeparatorText_t>("igSeparatorText");
            g_sameLine = Find<SameLine_t>("igSameLine");
            auto addSectionItem = Find<AddSectionItem_t>("AddSectionItem");

            if (!g_textWrappedV || !g_textColoredV || !g_button || !g_checkbox || !g_sliderInt || !g_inputInt ||
                !g_pushID || !g_popID || !g_pushItemWidth || !g_popItemWidth || !g_sliderFloat ||
                !g_colorEdit3 || !g_spacing || !g_separatorText || !g_sameLine || !addSectionItem) {
                Log("ERROR: this version of SKSE Menu Framework is missing something we need, so there is no in-game menu.");
                return;
            }

            addSectionItem("Chest Glow/Settings", Render);
            Log("Added the Chest Glow page to SKSE Menu Framework.");
        }
    }

    void OnDataLoaded()
    {
        LoadSettings();
        if (!CreateShaders()) {
            return;
        }
        if (!CreateLightForms()) {
            Log("ERROR: could not create the surrounding lights. That option won't work.");
            g_settings.lightSurroundings = false;
        }
        auto* events = RE::ScriptEventSourceHolder::GetSingleton();
        if (!events) {
            Log("ERROR: could not access game events.");
            return;
        }
        events->AddEventSink<RE::TESObjectLoadedEvent>(&g_objectLoadedListener);
        events->AddEventSink<RE::TESContainerChangedEvent>(&g_containerChangedListener);
        events->AddEventSink<RE::TESActivateEvent>(&g_activateListener);
        events->AddEventSink<RE::TESCellAttachDetachEvent>(&g_cellAttachListener);
        if (auto* crosshair = SKSE::GetCrosshairRefEventSource()) {
            crosshair->AddEventSink(&g_crosshairListener);
        }
        FindMerchantChests();
        StartScanner();
        StartAnimator();
        Log("Chest Glow is running.");

        Menu::Register();
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
    SKSE::Init(skse);

    if (auto* serialization = SKSE::GetSerializationInterface()) {
        serialization->SetUniqueID('CGLW');
        serialization->SetSaveCallback(OnGameSaved);
        serialization->SetLoadCallback(OnGameLoaded);
        serialization->SetRevertCallback(OnGameReverted);
    }

    SKSE::GetMessagingInterface()->RegisterListener([](SKSE::MessagingInterface::Message* message) {
        switch (message->type) {
        case SKSE::MessagingInterface::kDataLoaded:
            OnDataLoaded();
            break;
        case SKSE::MessagingInterface::kPreLoadGame:
            g_inWorld = false;  // pause scanning while a save loads
            RemoveAllSeamLights();
            // Keep the container list: when a save loads in an area that's already loaded,
            // the game doesn't announce its containers again. Old entries are harmless,
            // since every check makes sure the chest is visible and close by.
            break;
        case SKSE::MessagingInterface::kPostLoadGame:
        case SKSE::MessagingInterface::kNewGame:
            g_scansToSkip = 2;  // give the game a few seconds to settle
            g_logNextScan = true;
            g_inWorld = true;
            break;
        default:
            break;
        }
    });

    return true;
}
