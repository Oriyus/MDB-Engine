// Lua bindings: audio.* (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"

namespace Engine {

    void ScriptEngine::Impl::BindAudioApi() {
        sol::state& lua = *Lua;
        (void)lua;
        // ---- audio: one-shots, and the AudioSource view handed out by e.audio
        sol::table audio = lua.create_named_table("audio");
        // ---- bus effects: low-pass, echo and reverb on a whole bus (reset when Play stops)
        auto busOf = [](const std::string& name) { return LuaAudioBus(name); };
        audio.set_function("set_effects", [this, busOf](const std::string& bus, sol::optional<sol::table> t) {
            const AudioBus b = busOf(bus);
            AudioBusEffects fx;
            if (t) {
                fx.LowPass = t->get<sol::optional<float>>("lowpass").value_or(0.0f);
                auto part = [&](const char* key, float& wet, float& a, const char* an, float& b2, const char* bn) {
                    const sol::object o = (*t)[key];
                    if (o.is<float>()) wet = o.as<float>();
                    else if (o.is<sol::table>()) {
                        const sol::table p = o.as<sol::table>();
                        wet = p.get<sol::optional<float>>("wet").value_or(0.3f);
                        a = p.get<sol::optional<float>>(an).value_or(a);
                        b2 = p.get<sol::optional<float>>(bn).value_or(b2);
                    }
                    else if (o.valid() && o.get_type() != sol::type::lua_nil)
                        throw std::runtime_error(std::string("audio.set_effects: ") + key + " is a number (wet) or a table");
                };
                part("reverb", fx.ReverbWet, fx.ReverbRoom, "room", fx.ReverbDamping, "damping");
                part("echo", fx.EchoWet, fx.EchoDelay, "delay", fx.EchoDecay, "decay");
            }
            if (Audio) Audio->SetBusEffects(b, fx);
        });
        audio.set_function("effects", [this, busOf](const std::string& bus, sol::this_state s) {
            sol::state_view L(s);
            const AudioBusEffects fx = Audio ? Audio->GetBusEffects(busOf(bus)) : AudioBusEffects{};
            sol::table t = L.create_table();
            t["lowpass"] = fx.LowPass;
            t["reverb"] = L.create_table_with("wet", fx.ReverbWet, "room", fx.ReverbRoom, "damping", fx.ReverbDamping);
            t["echo"] = L.create_table_with("wet", fx.EchoWet, "delay", fx.EchoDelay, "decay", fx.EchoDecay);
            return t;
        });
        audio.set_function("clear_effects", [this, busOf](sol::optional<std::string> bus) {
            if (!Audio) return;
            if (bus) Audio->SetBusEffects(busOf(*bus), AudioBusEffects{});
            else Audio->ClearEffects();
        });
        audio.set_function("level", [this, busOf](const std::string& bus) {   // peak of the bus's output lately, 0..1+
            if (!Audio) return 0.0f;
            if (bus == "master") { float m = 0.0f; for (int i = 0; i < kAudioBusCount; i++) m = std::max(m, Audio->BusLevel((AudioBus)i)); return m; }
            return Audio->BusLevel(busOf(bus));
        });
        audio.set_function("occlusion", [this](const ScriptEntity& e) { return Audio && e.Valid() ? Audio->SourceOcclusion(e.Handle) : 0.0f; });
        // The room sound at the listener from the Reverb Zones (eased): { wet, room, damping, echo_wet, echo_delay,
        // echo_decay, weight, zone (entity or nil) }
        audio.set_function("reverb", [this](sol::this_state ts) {
            sol::state_view L(ts);
            sol::table t = L.create_table();
            const AudioReverb r = Audio ? Audio->CurrentReverb() : AudioReverb{};
            t["wet"] = r.Wet; t["room"] = r.Room; t["damping"] = r.Damping;
            t["echo_wet"] = r.EchoWet; t["echo_delay"] = r.EchoDelay; t["echo_decay"] = r.EchoDecay;
            t["weight"] = r.Weight;
            if (r.Zone != entt::null && ActiveScene && ActiveScene->Registry().valid(r.Zone)) t["zone"] = Wrap(r.Zone);
            return t;
        });
        audio.set_function("reverb_level", [this]() { return Audio ? Audio->ReverbLevel() : 0.0f; });
        // The reverbs heard now, one per zone: { { zone (entity or nil), weight, wet, room, damping, echo_wet, echo_delay,
        // echo_decay, level } }, largest weight first
        audio.set_function("reverbs", [this](sol::this_state ts) {
            sol::state_view L(ts);
            sol::table list = L.create_table();
            if (!Audio) return list;
            auto slots = Audio->ReverbSlots();
            std::stable_sort(slots.begin(), slots.end(), [](const AudioReverbSlot& a, const AudioReverbSlot& b) { return a.Weight > b.Weight; });
            int n = 1;
            for (const AudioReverbSlot& s : slots) {
                sol::table t = L.create_table();
                if (s.Zone != entt::null && ActiveScene && ActiveScene->Registry().valid(s.Zone)) t["zone"] = Wrap(s.Zone);
                t["weight"] = s.Weight; t["wet"] = s.Wet; t["room"] = s.Room; t["damping"] = s.Damping;
                t["echo_wet"] = s.EchoWet; t["echo_delay"] = s.EchoDelay; t["echo_decay"] = s.EchoDecay; t["level"] = s.Level;
                list[n++] = t;
            }
            return list;
        });
        // How a source is heard: { around (round a corner), corner (vec3 or nil), length (path, m), direct (share of the
        // straight rays blocked), bend (degrees), heard (where the voice is placed), occlusion }
        audio.set_function("path", [this](const ScriptEntity& e, sol::this_state ts) {
            sol::state_view L(ts);
            sol::table t = L.create_table();
            if (!Audio || !e.Valid()) return t;
            const AudioSourcePath p = Audio->SourcePath(e.Handle);
            t["around"] = p.Around;
            if (p.Around) t["corner"] = p.Corner;
            t["length"] = p.Length; t["direct"] = p.Direct; t["bend"] = p.Bend; t["heard"] = p.Heard;
            t["occlusion"] = Audio->SourceOcclusion(e.Handle);
            return t;
        });
        // Binaural 3D sound (headphones; AudioMix::Hrtf): hrtf([on]) -> on. binaural(e) -> { on, azimuth, elevation,
        // delay_left, delay_right (ms), alpha_left, alpha_right, left, right (output peaks) } or nil
        audio.set_function("hrtf", [this](sol::optional<bool> on) {
            if (!Audio) return false;
            if (on) { AudioMix m = Audio->GetMix(); m.Hrtf = *on; Audio->SetMix(m); }
            return Audio->GetMix().Hrtf;
        });
        audio.set_function("binaural", [this](const ScriptEntity& e, sol::this_state ts) -> sol::object {
            sol::state_view L(ts);
            AudioBinaural b;
            if (!Audio || !e.Valid() || !Audio->Binaural(e.Handle, b)) return sol::make_object(L, sol::lua_nil);
            sol::table t = L.create_table();
            t["on"] = b.On; t["azimuth"] = b.Azimuth; t["elevation"] = b.Elevation;
            t["delay_left"] = b.DelayLeft; t["delay_right"] = b.DelayRight;
            t["alpha_left"] = b.AlphaLeft; t["alpha_right"] = b.AlphaRight;
            t["left"] = b.PeakLeft; t["right"] = b.PeakRight;
            return t;
        });
        // Streaming long files: stream_threshold([bytes]) -> bytes (files at least this big stream; 0 = never),
        // streaming() -> voices reading from disk now, is_streaming(e)
        audio.set_function("stream_threshold", [this](sol::optional<double> bytes) -> double {
            if (!Audio) return 0.0;
            if (bytes) Audio->SetStreamThreshold((uint64_t)std::max(*bytes, 0.0));
            return (double)Audio->StreamThreshold();
        });
        audio.set_function("streaming", []() { return AudioEngine::StreamingVoices(); });
        audio.set_function("is_streaming", [this](const ScriptEntity& e) { return Audio && e.Valid() && Audio->SourceStreaming(e.Handle); });
        BindMusic(lua);
        auto soundOpts = [](const sol::optional<sol::table>& o, float& volume, float& pitch, AudioBus& bus) {
            volume = o ? o->get<sol::optional<float>>("volume").value_or(1.0f) : 1.0f;
            pitch = o ? o->get<sol::optional<float>>("pitch").value_or(1.0f) : 1.0f;
            bus = AudioBus::SFX;
            if (o) if (auto b = o->get<sol::optional<std::string>>("bus")) bus = LuaAudioBus(*b);
        };
        audio.set_function("play", [this, soundOpts](const std::string& clip, sol::optional<sol::table> opts) {
            float v, p;
            AudioBus b;
            soundOpts(opts, v, p, b);
            if (Audio) Audio->Play(clip, v, p, b);
        });
        audio.set_function("play_at", [this, soundOpts](const std::string& clip, const glm::vec3& pos, sol::optional<sol::table> opts) {
            float v, p;
            AudioBus b;
            soundOpts(opts, v, p, b);
            if (Audio) Audio->PlayAt(clip, pos, v, p, b);
        });
        // The mix: "master" or a bus name. In the game these are the player's settings (saved when it quits);
        // in the editor, Stop puts back the mix Play began with.
        audio.set_function("set_volume", [this](const std::string& bus, float v) {
            if (!Audio) return;
            if (bus == "master") Audio->SetMasterVolume(v); else Audio->SetBusVolume(LuaAudioBus(bus), v);
        });
        audio.set_function("volume", [this](const std::string& bus) -> float {
            if (bus == "master") return Audio ? Audio->GetMasterVolume() : 1.0f;
            const AudioBus b = LuaAudioBus(bus);
            return Audio ? Audio->GetBusVolume(b) : 1.0f;
        });
        audio.set_function("set_muted", [this](const std::string& bus, bool m) {
            if (!Audio) return;
            if (bus == "master") Audio->SetMasterMuted(m); else Audio->SetBusMuted(LuaAudioBus(bus), m);
        });
        audio.set_function("muted", [this](const std::string& bus) -> bool {
            if (bus == "master") return Audio && Audio->IsMasterMuted();
            const AudioBus b = LuaAudioBus(bus);
            return Audio && Audio->IsBusMuted(b);
        });
        // The game pause as the audio sees it, and a test hook that pauses it (until simulate_pause(false) or Stop)
        audio.set_function("paused", [this]() { return Audio && Audio->IsPaused(); });
        audio.set_function("simulate_pause", [this](bool on) { if (Audio) Audio->SetTestPaused(on); });
        audio.set_function("buses", [](sol::this_state ts) {
            sol::state_view L(ts);
            sol::table out = L.create_table();
            for (int i = 0; i < kAudioBusCount; i++) out[i + 1] = std::string(AudioBusName((AudioBus)i));
            return out;
        });
        audio.set_function("voices", [this](sol::optional<std::string> bus) -> int {
            if (!Audio) return 0;
            return (int)(bus ? Audio->VoiceCount(LuaAudioBus(*bus)) : Audio->VoiceCount());
        });

    }

} // namespace Engine
