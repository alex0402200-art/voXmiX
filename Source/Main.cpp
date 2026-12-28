#include "Engine.h"
#include "YouTube.h"
#include <juce_gui_extra/juce_gui_extra.h>
#include <BinaryData.h>

//==============================================================================
struct PluginWindow : DocumentWindow {
    PluginWindow(AudioProcessorEditor* e, const String& windowId, const String& title, std::function<void()> onClose)
        : DocumentWindow(title, Colours::black, DocumentWindow::closeButton), id(windowId), cb(std::move(onClose)) {
        setUsingNativeTitleBar(true); setContentOwned(e,true); setVisible(true); centreWithSize(getWidth(),getHeight()); }
    void closeButtonPressed() override { auto f = cb; MessageManager::callAsync(f); }   // tutup setelah event selesai, aman dari hapus diri sendiri
    String id;
    std::function<void()> cb;
};

// Meneruskan perubahan parameter dari plugin "utama" (yang jendelanya dibuka) ke salinannya di channel lain,
// sehingga satu pengaturan plugin berlaku untuk semua channel. Satu arah saja, jadi tidak ada putaran balik.
struct ParamMirror : AudioProcessorListener {
    ParamMirror(AudioProcessor& m, AudioProcessor& f) : master(m), follower(f) { master.addListener(this); }
    ~ParamMirror() override { master.removeListener(this); }
    void audioProcessorParameterChanged(AudioProcessor*, int index, float value) override {
        auto& ps = follower.getParameters();
        if (isPositiveAndBelow(index, ps.size())) ps[index]->setValue(value);
    }
    void audioProcessorChanged(AudioProcessor*, const ChangeDetails&) override {}
    AudioProcessor& master; AudioProcessor& follower;
};

//==============================================================================
// Folder data permanen: %APPDATA%\\VoxMix (tidak terhapus saat update/uninstall)
static File dataDir() {
    auto d = File::getSpecialLocation(File::userApplicationDataDirectory).getChildFile("VoxMix");
    d.createDirectory(); return d;
}

class MainComponent : public Component, private Timer, private Thread {
public:
    MainComponent() : Thread("PluginScan"),
        web(WebBrowserComponent::Options{}
            .withBackend(WebBrowserComponent::Options::Backend::webview2)
            .withWinWebView2Options(WebBrowserComponent::Options::WinWebView2{}
                .withUserDataFolder(dataDir().getChildFile("WebView")))
            .withNativeIntegrationEnabled()
            .withResourceProvider([](const String& url) -> std::optional<WebBrowserComponent::Resource> {
                if (url == "/" || url == "/index.html") {
                    auto* d = reinterpret_cast<const std::byte*>(BinaryData::voXmiX_mixer_html);
                    return WebBrowserComponent::Resource{ std::vector<std::byte>(d, d + BinaryData::voXmiX_mixer_htmlSize), String("text/html") };
                }
                return std::nullopt; })
            .withEventListener("msg", [this](var v) { onMsg(v); }))
    {
        addAndMakeVisible(web);
        web.goToURL(WebBrowserComponent::getResourceProviderRoot());
        pluginFmt.addDefaultFormats();
        savedPlugins = parseXML(dataDir().getChildFile("plugins.xml")); migrateSaved();
        if (auto xml = parseXML(listCache())) { KnownPluginList known; known.recreateFromXml(*xml); plugins = known.getTypes(); }
        setSize(720, 758);
        mainMgr.initialise(2, 2, nullptr, true);
        mainMgr.addAudioCallback(&engine);
        cableMgr.initialise(2, 0, nullptr, true);
        cableMgr.closeAudioDevice();   // jangan menyadap mic default; baru dibuka saat sumber musik dipilih
        cableMgr.addAudioCallback(&engine.tap);
        startTimerHz(30);
    }
    ~MainComponent() override {
        stopThread(5000); stopTimer(); savePluginStates(); windows.clear(); youtube.reset();
        for (int k = 0; k < 2; ++k) loadingMarker(k).deleteFile();
        for (auto& m : mirror) m.reset();   // lepas pendengar sebelum plugin dibuang
        cableMgr.removeAudioCallback(&engine.tap); mainMgr.removeAudioCallback(&engine);
        for (auto& s : engine.strips) { s.tone.set(nullptr, 48000, 512); s.fx.set(nullptr, 48000, 512); }
    }
    void resized() override { web.setBounds(getLocalBounds()); }

private:
    void emit(const DynamicObject::Ptr& o) { web.emitEventIfBrowserIsVisible("host", var(o.get())); }
    void say(const String& t) { auto* o = new DynamicObject(); o->setProperty("type", "say"); o->setProperty("text", t); emit(o); }

    // channel UI -> indeks strip: "1" (mic) = 0, "music" = 1
    static int chIndex(const var& v) {
        const auto s = v.toString();
        return s == "music" ? 1 : s == "1" ? 0 : -1;
    }

    void onMsg(const var& v) {
        auto t = v["type"].toString();
        if (t == "state")            applyState(v);
        else if (t == "source")      setSource(chIndex(v["ch"]), v["kind"].toString());
        else if (t == "settings")    applySettings(v["ST"]);
        else if (t == "getDevices")  sendDevices();
        else if (t == "ready")       { sendDevices(); if (!plugins.isEmpty()) sendPlugins(); if (!isThreadRunning()) startThread(); }   // pindai di belakang layar
        else if (t == "scanPlugins") { if (!isThreadRunning()) startThread(); }
        else if (t == "plugin")      loadPlugin(0, v["name"].toString());    // plugin tone: satu untuk semua channel
        else if (t == "fxplugin")    loadPlugin(1, v["name"].toString());    // plugin efek vokal: satu untuk semua channel
        else if (t == "openPlugin")  openEditor(v["slot"].toString() == "fx" ? 1 : 0);
        else if (t == "youtube")     openYouTube();
    }

    // ---- state dari UI -> engine
    void applyState(const var& v) {
        static const char* ids[] = { "1", "music" };
        auto c = v["S"]["c"]; auto f = v["S"]["f"]; MixParams m;
        for (int i = 0; i < kStrips; ++i) {
            auto s = c[ids[i]]; auto k = s["k"]; auto tg = s["t"]; auto& p = m.s[i];
            p.gain = (float)(double) k["gain"]; p.pan = (float)(double) k["pan"]; p.high = (float)(double) k["high"];
            p.mid = (float)(double) k["mid"]; p.low = (float)(double) k["low"]; p.comp = (float)(double) k["comp"];
            p.gate = (float)(double) k["gate"]; p.rtime = (float)(double) k["rtime"]; p.delay = (float)(double) k["delay"];
            p.fxmix = (float)(double) k["fxmix"]; p.level = (float)(double) k["level"]; p.fader = (float)(double) f[ids[i]];
            p.pad = (bool) tg["pad"]; p.mute = (bool) tg["mute"]; p.solo = (bool) tg["solo"]; p.pfl = (bool) tg["pfl"];
            p.chon = (bool) tg["chon"]; p.eqon = (bool) tg["eqon"]; p.compon = (bool) tg["compon"]; p.gateon = (bool) tg["gateon"];
            p.fxon = (bool) tg["fxon"]; p.hpf = (bool) tg["hpf"];
            auto e7 = s["e7"]; for (int b = 0; b < 7; ++b) p.e7[b] = (float)(double) e7[b];
            auto eo = s["e7on"]; p.e7on = eo.isVoid() ? true : (bool) eo;
            auto ft = s["fxtype"].toString(); p.fxtype = ft == "room" ? 1 : ft == "echo" ? 2 : ft == "dangdut" ? 3 : ft == "nyes" ? 4 : 0;
        }
        m.masterL = (float)(double) f["masterL"]; m.masterR = (float)(double) f["masterR"]; m.talking = (bool) v["talking"];
        mixNow = m; engine.setParams(m);
    }

    void setSource(int i, const String& kind) {
        if (i < 0 || i >= kStrips) return;
        engine.strips[i].src = kind == "mic" ? Strip::Mic : kind == "cable" ? Strip::Cable : Strip::Off;
    }

    // ---- YouTube: jendela milik VoxMix di separuh kiri (suaranya diatur channel Musik), VoxMix di separuh kanan
    void openYouTube() {
        if (youtube != nullptr) { youtube->setMinimised(false); youtube->toFront(true); return; }
        Rectangle<int> area(0, 0, 1280, 720);
        if (auto* d = Desktop::getInstance().getDisplays().getPrimaryDisplay()) area = d->userArea;
        const int half = area.getWidth() / 2;
        if (auto* w = getTopLevelComponent()) w->setBounds(area.getX() + half, area.getY(), area.getWidth() - half, area.getHeight());
        Component::SafePointer<MainComponent> safe(this);
        youtube = std::make_unique<YouTubeWindow>(dataDir().getChildFile("YouTubeView"), area.withWidth(half), [safe] {
            if (safe != nullptr) { safe->youtube.reset(); safe->ytPeak[0] = safe->ytPeak[1] = 0; safe->applySettings(safe->settings); } });
        applySettings(settings);   // selama jendela ini terbuka, VB-Cable tidak disadap (supaya lagu tidak dobel)
        if (defaultOutputIsCable()) say("Speaker Windows masih CABLE Input. Ganti ke Speakers supaya lagu terdengar");
        else say("YouTube dibuka di kiri, atur lewat channel Musik");
    }
    bool defaultOutputIsCable() {
        if (auto* ty = mainMgr.getCurrentDeviceTypeObject()) {
            const auto names = ty->getDeviceNames(false); const int i = ty->getDefaultDeviceIndex(false);
            return isPositiveAndBelow(i, names.size()) && names[i].containsIgnoreCase("cable");
        }
        return false;
    }
    // Hitungannya disamakan dengan Engine (channel Musik = strip 1)
    void updateYouTube() {
        if (youtube == nullptr) return;
        const auto& p = mixNow.s[1];
        const bool anySolo = mixNow.s[0].solo || p.solo, anyPfl = mixNow.s[0].pfl || p.pfl;
        auto lin = [](float db) { return db <= -60.f ? 0.f : Decibels::decibelsToGain(db); };
        float gl = 0, gr = 0;
        if (anyPfl) gl = gr = p.pfl ? p.level / 75.f : 0.f;
        else if (p.chon && !p.mute && (!anySolo || p.solo)) {
            const float fg = lin(p.fader) * (mixNow.talking ? 0.18f : 1.f) * p.level / 75.f * 1.4142f;
            const float a = (jlimit(-100.f, 100.f, p.pan) + 100.f) / 200.f * MathConstants<float>::halfPi;
            gl = fg * std::cos(a) * lin(mixNow.masterL); gr = fg * std::sin(a) * lin(mixNow.masterR);
        }
        String js(kYouTubeScript);
        js << "({a:" << Decibels::decibelsToGain(p.gain + (p.pad ? -20.f : 0.f)) << ",l:" << gl << ",r:" << gr
           << ",eq:[" << (p.eqon ? p.low : 0.f) << "," << (p.eqon ? p.mid : 0.f) << "," << (p.eqon ? p.high : 0.f) << "],e7:[";
        for (int b = 0; b < 7; ++b) js << (b ? "," : "") << (p.e7on ? p.e7[b] : 0.f);
        js << "]})";
        Component::SafePointer<MainComponent> safe(this);
        youtube->web->evaluateJavascript(js, [safe](WebBrowserComponent::EvaluationResult r) {
            if (safe == nullptr) return;
            if (auto* v = r.getResult())
                if (auto* a = v->getArray())
                    if (a->size() == 2)
                        for (int c = 0; c < 2; ++c) safe->ytPeak[c] = jmax(safe->ytPeak[c], (float) (double) a->getReference(c));
        });
    }

    // ---- perangkat audio
    void sendDevices() {
        auto* o = new DynamicObject(); o->setProperty("type", "devices");
        Array<var> in, out;
        if (auto* ty = mainMgr.getCurrentDeviceTypeObject()) {
            for (auto& n : ty->getDeviceNames(true))  in.add(n);
            for (auto& n : ty->getDeviceNames(false)) out.add(n);
        }
        o->setProperty("inputs", in); o->setProperty("outputs", out); emit(o);
    }
    // Default Windows bisa berupa VB-Cable (supaya YouTube masuk ke kabel). VoxMix sendiri tidak boleh
    // memakai kabel itu sebagai mic/speaker: suaranya berputar di kabel dan tidak terdengar.
    static String skipCable(const StringArray& names, int def) {
        auto isCable = [](const String& n) { return n.containsIgnoreCase("cable") || n.containsIgnoreCase("vb-audio"); };
        if (isPositiveAndBelow(def, names.size()) && !isCable(names[def])) return names[def];
        for (auto& n : names) if (!isCable(n) && (n.containsIgnoreCase("speaker") || n.containsIgnoreCase("headphone") || n.containsIgnoreCase("microphone"))) return n;
        for (auto& n : names) if (!isCable(n) && !n.containsIgnoreCase("stereo mix")) return n;
        return {};
    }
    void applySettings(const var& st) {
        if (!st.isObject()) return;
        settings = st;
        auto inV = st["inV"].toString(), inM = st["inM"].toString(), out = st["out"].toString();
        if (youtube != nullptr) inM = {};
        if (auto* ty = mainMgr.getCurrentDeviceTypeObject()) {   // kosong = pakai default Windows
            const auto inputs = ty->getDeviceNames(true);
            const auto outputs = ty->getDeviceNames(false);
            const int defaultInput = ty->getDefaultDeviceIndex(true);
            const int defaultOutput = ty->getDefaultDeviceIndex(false);
            if (inV.isEmpty()) inV = skipCable(inputs, defaultInput);
            if (out.isEmpty()) out = skipCable(outputs, defaultOutput);
        }
        int bs = (int) st.getProperty("lat", 2); static const int sizes[] = { 64, 128, 256, 512, 1024 };
        const int size = sizes[jlimit(0, 4, bs)];
        if (inV != lastIn || out != lastOut) llFailed = false;   // perangkat lain: coba Low Latency lagi
        if (inV != lastIn || out != lastOut || size != lastBuf || mainMgr.getCurrentAudioDevice() == nullptr) {
            lastIn = inV; lastOut = out; lastBuf = size;
            openMain();
        }
        if (inM != lastCable || (inM.isNotEmpty() && cableMgr.getCurrentAudioDevice() == nullptr)) {
            if (inM.isEmpty()) cableMgr.closeAudioDevice();   // belum ada Stereo Mix / VB-Cable: musik senyap
            else openCable(inM);
            lastCable = inM;
        }
    }
    // Mic -> speaker: pakai mode Low Latency Windows kalau driver mendukung, kalau tidak kembali ke mode biasa.
    String applyMain() {
        auto s = mainMgr.getAudioDeviceSetup();
        s.inputDeviceName = lastIn; s.outputDeviceName = lastOut; s.bufferSize = lastBuf;
        s.useDefaultInputChannels = true; s.useDefaultOutputChannels = true;
        return mainMgr.setAudioDeviceSetup(s, true);
    }
    void openMain() {
        llWait = 0;
        if (!llFailed) {
            mainMgr.setCurrentAudioDeviceType(kLowLatency, true);
            if (mainMgr.getCurrentAudioDeviceType() == kLowLatency && applyMain().isEmpty() && mainMgr.getCurrentAudioDevice() != nullptr) {
                llWait = 3; llCalls = engine.calls.load();   // 3 detik lagi dicek apakah suaranya benar jalan
                return;
            }
            llFailed = true;
        }
        mainMgr.setCurrentAudioDeviceType("Windows Audio", true);
        auto err = applyMain(); if (err.isNotEmpty()) say("Perangkat: " + err);
    }
    void checkMain() {
        auto* d = mainMgr.getCurrentAudioDevice();
        if (llWait > 0 && --llWait == 0 && (d == nullptr || !d->isPlaying() || engine.calls.load() == llCalls)) {
            llFailed = true; mainMgr.closeAudioDevice(); openMain(); d = mainMgr.getCurrentAudioDevice();
        }
        String t("Perangkat suara tidak terbuka");
        if (d != nullptr && d->getCurrentSampleRate() > 0) {
            const double ms = (d->getInputLatencyInSamples() + d->getOutputLatencyInSamples()) * 1000.0 / d->getCurrentSampleRate();
            t = String("Mode ") + (mainMgr.getCurrentAudioDeviceType() == kLowLatency ? "Low Latency" : "biasa")
              + ", buffer asli " + String(d->getCurrentBufferSizeSamples()) + " sampel, delay sekitar " + String(roundToInt(ms)) + " ms";
        }
        auto* o = new DynamicObject(); o->setProperty("type", "latency"); o->setProperty("text", t); emit(o);
    }
    void openCable(const String& name) {
        auto cs = cableMgr.getAudioDeviceSetup(); cs.inputDeviceName = name; cs.outputDeviceName = {};
        cs.useDefaultInputChannels = true; cs.useDefaultOutputChannels = false;
        cableError = cableMgr.setAudioDeviceSetup(cs, true); if (cableError.isNotEmpty()) say("VB-Cable: " + cableError);
    }
    // Tiap ~1 detik: kalau pengambil suara musik berhenti (JUCE mematikannya saat kabel diam), buka lagi.
    // Status dikirim ke layar setelan supaya kelihatan macetnya di mana.
    void checkCable() {
        const auto calls = engine.tap.calls.load();
        auto* d = cableMgr.getCurrentAudioDevice();
        const bool running = d != nullptr && d->isPlaying() && calls != lastCalls;
        lastCalls = calls;
        cableStall = running || lastCable.isEmpty() ? 0 : cableStall + 1;
        if (cableStall >= 3) {
            cableStall = 0; ++cableRestarts;
            cableMgr.closeAudioDevice();   // tanpa ditutup dulu, setup yang sama tidak dibuka ulang
            openCable(lastCable);
        }
        auto* out = mainMgr.getCurrentAudioDevice();
        const float db = Decibels::gainToDecibels(engine.tap.level.exchange(0), -99.f);
        String t;
        if (youtube != nullptr) {
            t << "Musik dari: jendela YouTube VoxMix";
            if (defaultOutputIsCable()) t << "\nSpeaker Windows masih CABLE Input, ganti ke Speakers";
        } else {
        t << "Musik dari: " << (lastCable.isEmpty() ? String("(belum dipilih)") : lastCable)
          << "\nPengambil suara: " << (running ? "jalan" : "BERHENTI") << ", nyala ulang " << cableRestarts << "x"
          << "\nSuara masuk: " << (db <= -90.f ? String("diam") : String(roundToInt(db)) + " dB")
          << "\nKeluar ke: " << (out != nullptr ? out->getName() : String("(tidak ada)"));
        if (cableError.isNotEmpty()) t << "\nError: " << cableError;
        }
        auto* o = new DynamicObject(); o->setProperty("type", "cable"); o->setProperty("text", t); emit(o);
    }

    // ---- plugin VST3
    void run() override {   // thread: pindai plugin
        KnownPluginList list;
        if (auto xml = parseXML(listCache())) list.recreateFromXml(*xml);
        list.clearBlacklistedFiles();                          // daftar lewati dibaca dari scan-crash.txt
        for (auto& d : list.getTypes())                        // buang plugin yang sudah dihapus
            for (auto* f : pluginFmt.getFormats())
                if (d.pluginFormatName == f->getName() && !f->doesPluginStillExist(d)) list.removeType(d);
        const auto pedal = dataDir().getChildFile("scan-crash.txt");   // plugin yang membuat crash saat dipindai
        for (auto* f : pluginFmt.getFormats()) {
            PluginDirectoryScanner sc(list, *f, f->getDefaultLocationsToSearch(), true, pedal);
            String n; while (!threadShouldExit() && sc.scanNextFile(true, n)) {}
        }
        if (threadShouldExit()) return;                       // aplikasi sedang ditutup
        if (auto xml = list.createXml()) xml->writeTo(listCache());
        auto types = list.getTypes();
        const int skipped = list.getBlacklistedFiles().size();
        MessageManager::callAsync([safe = Component::SafePointer<MainComponent>(this), types, skipped] {
            if (safe == nullptr) return;
            safe->plugins = types; safe->sendPlugins();
            if (skipped > 0) safe->say(String(skipped) + " plugin bermasalah dilewati");
        });
    }
    static File listCache() { return dataDir().getChildFile("plugin-list.xml"); }
    void sendPlugins() {
        auto* o = new DynamicObject(); o->setProperty("type", "plugins"); Array<var> l;
        for (auto& d : plugins) l.add(d.name);
        o->setProperty("list", l); emit(o);
    }
    // Satu pilihan plugin untuk SEMUA channel. slot: 0 = tone, 1 = efek vokal.
    // Tiap channel tetap memegang salinan plugin-nya sendiri (plugin menyimpan keadaan audio di dalamnya,
    // jadi satu instance tidak bisa dipakai dua sinyal sekaligus). Salinan mulai dengan setelan yang sama,
    // dan perubahan di jendela plugin diteruskan ke semua salinan (ParamMirror).
    using PluginList = std::vector<std::unique_ptr<AudioPluginInstance>>;
    static String key(int slot) { return slot ? "fx" : "tone"; }
    PluginSlot& slotOf(int strip, int slot) { return slot ? engine.strips[strip].fx : engine.strips[strip].tone; }

    void loadPlugin(int slot, const String& name) {
        const int seq = ++loadSeq[slot];          // pilihan baru membatalkan pemuatan lama yang belum selesai
        mirror[slot].reset();
        closeEditor(slot);
        if (name.isEmpty() || name == "null") { unloadPlugin(slot); return; }
        for (auto& d : plugins)
            if (d.name == name) {
                const auto marker = loadingMarker(slot);
                if (marker.loadFileAsString() == name) {          // terakhir kali crash saat memuatnya: jangan ulangi otomatis
                    marker.deleteFile(); sendPlugFail(slot);
                    say("Plugin dilewati karena crash: " + name);
                    return;
                }
                marker.replaceWithText(name);
                createCopies(slot, d, name, seq, std::make_shared<MemoryBlock>(), std::make_shared<PluginList>()); return;
            }
        failPlugin(slot, "Plugin tidak ditemukan (pindai ulang)");
    }
    // Buat satu salinan per channel, berurutan. Salinan pertama = plugin utama (state tersimpan dipulihkan ke sini),
    // salinan berikutnya menerima state yang sama. Baru setelah semuanya siap, dipasang sekaligus.
    void createCopies(int slot, PluginDescription desc, String name, int seq, std::shared_ptr<MemoryBlock> st, std::shared_ptr<PluginList> inst) {
        if (seq != loadSeq[slot]) return;
        if ((int) inst->size() >= kStrips) { installPlugins(slot, name, *inst); return; }
        pluginFmt.createPluginInstanceAsync(desc, engine.sr, engine.maxBlock,
            [this, slot, desc, name, seq, st, inst](std::unique_ptr<AudioPluginInstance> p, const String& err) {
                if (seq != loadSeq[slot]) return;                       // sudah ada pilihan yang lebih baru: buang ini
                if (!p) return failPlugin(slot, "Plugin gagal: " + err);
                if (!PluginSlot::stereoOk(*p)) return failPlugin(slot, "Plugin tidak mendukung stereo (2 masuk, 2 keluar)");
                if (inst->empty()) { restoreState(*p, key(slot), name); MemoryBlock fresh; p->getStateInformation(fresh); *st = fresh; }
                else if (st->getSize() > 0) p->setStateInformation(st->getData(), (int) st->getSize());
                inst->push_back(std::move(p));
                createCopies(slot, desc, name, seq, st, inst);
            });
    }
    void installPlugins(int slot, const String& name, PluginList& inst) {
        mirror[slot].reset();
        closeEditor(slot);                                              // editor lama harus tutup sebelum plugin lamanya dibuang
        for (int i = 0; i < kStrips; ++i) slotOf(i, slot).set(std::move(inst[(size_t) i]), engine.sr, engine.maxBlock);
        slotNames.set(key(slot), name);
        loadingMarker(slot).deleteFile();
        if (slotOf(0, slot).p != nullptr && slotOf(1, slot).p != nullptr)
            mirror[slot] = std::make_unique<ParamMirror>(*slotOf(0, slot).p, *slotOf(1, slot).p);
        say("Plugin siap (semua channel): " + name);
    }
    void unloadPlugin(int slot) {
        loadingMarker(slot).deleteFile();
        forgetState(key(slot)); releasePlugins(slot);
    }
    void releasePlugins(int slot) {
        loadingMarker(slot).deleteFile();
        slotNames.set(key(slot), {});
        for (int i = 0; i < kStrips; ++i) slotOf(i, slot).set(nullptr, engine.sr, engine.maxBlock);
    }
    // Gagal memuat: bongkar juga plugin lama, supaya mesin dan UI tetap sama (UI diberi tahu lewat "plugfail")
    void failPlugin(int slot, const String& msg) {
        mirror[slot].reset(); closeEditor(slot); savePluginStates(); releasePlugins(slot);
        say(msg);
        sendPlugFail(slot);
    }
    void sendPlugFail(int slot) {
        auto* o = new DynamicObject(); o->setProperty("type", "plugfail"); o->setProperty("slot", slot ? "fx" : "tone"); emit(o);
    }
    static File loadingMarker(int slot) { return dataDir().getChildFile("loading-" + key(slot) + ".txt"); }
    // Preset/setelan yang tidak terkirim per parameter disalin saat jendela plugin ditutup
    void syncCopies(int slot) {
        auto& main = slotOf(0, slot).p;
        auto& other = slotOf(1, slot);
        if (!main || !other.p) return;
        MemoryBlock mb; main->getStateInformation(mb);
        if (mb.getSize() == 0) return;
        const ScopedLock l(other.cs);
        other.p->setStateInformation(mb.getData(), (int) mb.getSize());
    }

    // ---- simpan / pulihkan pengaturan di dalam plugin (knob plugin, preset, dll)
    void savePluginStates() {
        XmlElement root("PLUGINS"); StringArray live;
        for (int s = 0; s < 2; ++s) {
            auto& slot = slotOf(0, s);   // slot hanya diubah dari thread UI; tidak perlu mengunci thread audio
            if (!slot.p) continue;
            MemoryBlock mb; slot.p->getStateInformation(mb);
            auto* e = root.createNewChildElement("SLOT");
            e->setAttribute("key", key(s)); e->setAttribute("name", slotNames.getValue(key(s), slot.p->getName()));
            e->setAttribute("data", mb.toBase64Encoding());
            live.add(key(s));
        }
        if (savedPlugins)   // simpan juga yang belum sempat dimuat (agar tidak hilang)
            for (auto* e : savedPlugins->getChildIterator())
                if (!live.contains(e->getStringAttribute("key"))) root.addChildElement(new XmlElement(*e));
        root.writeTo(dataDir().getChildFile("plugins.xml"));
        savedPlugins = std::make_unique<XmlElement>(root);
    }
    // Format lama menyimpan satu state per channel ("0tone", "3fx", ...); sekarang satu per jenis ("tone", "fx").
    void migrateSaved() {
        if (!savedPlugins) return;
        StringArray have;
        for (auto* e : savedPlugins->getChildWithTagNameIterator("SLOT")) have.add(e->getStringAttribute("key"));
        for (int k = savedPlugins->getNumChildElements(); --k >= 0;) {
            auto* e = savedPlugins->getChildElement(k);
            if (e == nullptr) continue;
            const auto kk = e->getStringAttribute("key");
            if (kk == "tone" || kk == "fx") continue;
            if (kk == "0tone" && !have.contains("tone")) e->setAttribute("key", "tone");
            else if (kk == "0fx" && !have.contains("fx")) e->setAttribute("key", "fx");
            else savedPlugins->removeChildElement(e, true);
        }
    }
    void restoreState(AudioPluginInstance& p, const String& k, const String& name) {
        if (!savedPlugins) return;
        for (auto* e : savedPlugins->getChildWithTagNameIterator("SLOT"))
            if (e->getStringAttribute("key") == k && e->getStringAttribute("name") == name) {
                MemoryBlock mb;
                if (mb.fromBase64Encoding(e->getStringAttribute("data"))) p.setStateInformation(mb.getData(), (int) mb.getSize());
                return;
            }
    }
    void forgetState(const String& k) {
        if (!savedPlugins) return;
        for (auto* e : savedPlugins->getChildWithTagNameIterator("SLOT"))
            if (e->getStringAttribute("key") == k) { savedPlugins->removeChildElement(e, true); return; }
    }

    void closeEditor(int slot) { for (int k = windows.size(); --k >= 0;) if (windows[k]->id == key(slot)) windows.remove(k); }
    void openEditor(int slot) {
        // Jendela sudah terbuka: cukup tampilkan di depan. createEditorIfNeeded() mengembalikan
        // editor yang SAMA; menutup jendela sesudahnya akan menghapus editor itu (crash).
        for (auto* w : windows) if (w->id == key(slot)) { w->toFront(true); return; }
        auto& pl = slotOf(0, slot).p;   // jendela memegang plugin utama (channel 1); salinan lain mengikuti
        if (!pl || !pl->hasEditor()) return say("Plugin ini tidak punya jendela");
        auto* editor = pl->createEditorIfNeeded();
        if (editor == nullptr) return say("Jendela plugin tidak dapat dibuat");
        const String title = String(slot ? "Efek vokal" : "Tone") + " (semua channel): " + slotNames.getValue(key(slot), pl->getName());
        windows.add(new PluginWindow(editor, key(slot), title, [this, slot] { syncCopies(slot); closeEditor(slot); }));
    }

    // ---- meter ke UI
    void timerCallback() override {
        if (tick % 30 == 0) { checkMain(); checkCable(); }
        if (tick % 2 == 0) updateYouTube();
        if (++tick % 60 == 0)   // tiap ~2 detik cek perangkat yang dicolok/dicabut
            if (auto* ty = mainMgr.getCurrentDeviceTypeObject()) {
                ty->scanForDevices();
                auto sig = ty->getDeviceNames(true).joinIntoString("|") + "#" + ty->getDeviceNames(false).joinIntoString("|");
                if (sig != lastSig) { lastSig = sig; sendDevices(); }
            }
        if (tick % 300 == 0) savePluginStates();
        auto* o = new DynamicObject(); o->setProperty("type", "meters");
        o->setProperty("l", Decibels::gainToDecibels(jmax(engine.peakL.exchange(0), ytPeak[0]), -99.f));
        o->setProperty("r", Decibels::gainToDecibels(jmax(engine.peakR.exchange(0), ytPeak[1]), -99.f)); emit(o);
        ytPeak[0] *= 0.6f; ytPeak[1] *= 0.6f;   // hasil dari halaman datang tidak tiap putaran
    }

    Engine engine; AudioDeviceManager mainMgr, cableMgr; AudioPluginFormatManager pluginFmt;
    Array<PluginDescription> plugins; OwnedArray<PluginWindow> windows;
    String lastIn, lastOut, lastCable, cableError; int lastBuf = 0, cableStall = 0, cableRestarts = 0; uint32 lastCalls = 0;
    static constexpr const char* kLowLatency = "Windows Audio (Low Latency Mode)";
    bool llFailed = false; int llWait = 0; uint32 llCalls = 0;
    MixParams mixNow; var settings; float ytPeak[2] = { 0, 0 }; std::unique_ptr<YouTubeWindow> youtube;
    String lastSig; int tick = 0; std::unique_ptr<XmlElement> savedPlugins; StringPairArray slotNames;
    std::unique_ptr<ParamMirror> mirror[2]; int loadSeq[2] = { 0, 0 };   // satu per jenis plugin (tone, efek)
    WebBrowserComponent web;
};

//==============================================================================
class VoxMixApp : public JUCEApplication {
public:
    const String getApplicationName() override { return "VoxMix"; }
    const String getApplicationVersion() override { return "1.0.1"; }
    void initialise(const String&) override { win = std::make_unique<Window>(); }
    void shutdown() override { win.reset(); }
private:
    struct Window : DocumentWindow {
        Window() : DocumentWindow("VoxMix", Colour(0xff101414), DocumentWindow::allButtons) {
            setUsingNativeTitleBar(true); setContentOwned(new MainComponent(), true);
            setResizable(true, true);
            // ukuran awal menyesuaikan layar (area kerja, di luar taskbar), selalu muat
            Rectangle<int> area(0, 0, 1280, 720);
            if (auto* d = Desktop::getInstance().getDisplays().getPrimaryDisplay()) area = d->userArea;
            int h = jmin(900, (int)(area.getHeight() * 0.92f));
            int w = jmin((int)((h - 40) * 1222.0 / 1287.0) + 16, (int)(area.getWidth() * 0.92f));
            setResizeLimits(400, 420, area.getWidth(), area.getHeight());
            centreWithSize(w, h);
            auto wf = dataDir().getChildFile("window.txt");
            if (wf.existsAsFile()) restoreWindowStateFromString(wf.loadFileAsString().trim());
            setVisible(true); }
        void closeButtonPressed() override {
            dataDir().getChildFile("window.txt").replaceWithText(getWindowStateAsString());
            JUCEApplication::getInstance()->systemRequestedQuit(); }
    };
    std::unique_ptr<Window> win;
};
START_JUCE_APPLICATION(VoxMixApp)
