#include "Engine.h"
#include <juce_gui_extra/juce_gui_extra.h>
#include <BinaryData.h>

//==============================================================================
struct PluginWindow : DocumentWindow {
    PluginWindow(AudioProcessorEditor* e,const String& n,std::function<void()> onClose)
        : DocumentWindow(n,Colours::black,DocumentWindow::closeButton), cb(std::move(onClose)) {
        setUsingNativeTitleBar(true); setContentOwned(e,true); setVisible(true); centreWithSize(getWidth(),getHeight()); }
    void closeButtonPressed() override { auto f = cb; MessageManager::callAsync(f); }   // tutup setelah event selesai, aman dari hapus diri sendiri
    std::function<void()> cb;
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
        savedPlugins = parseXML(dataDir().getChildFile("plugins.xml"));
        setSize(720, 758);
        mainMgr.initialise(2, 2, nullptr, true);
        mainMgr.addAudioCallback(&engine);
        cableMgr.initialise(2, 0, nullptr, true);
        cableMgr.closeAudioDevice();   // jangan menyadap mic default; baru dibuka saat sumber musik dipilih
        cableMgr.addAudioCallback(&engine.tap);
        startTimerHz(30);
    }
    ~MainComponent() override {
        stopThread(5000); stopTimer(); savePluginStates(); windows.clear();
        cableMgr.removeAudioCallback(&engine.tap); mainMgr.removeAudioCallback(&engine);
        for (auto& s : engine.strips) { s.tone.set(nullptr, 48000, 512); s.fx.set(nullptr, 48000, 512); }
    }
    void resized() override { web.setBounds(getLocalBounds()); }

private:
    void emit(const DynamicObject::Ptr& o) { web.emitEventIfBrowserIsVisible("host", var(o.get())); }
    void say(const String& t) { auto* o = new DynamicObject(); o->setProperty("type", "say"); o->setProperty("text", t); emit(o); }

    static int chIndex(const var& v) {
        const auto s = v.toString();
        if (s == "music") return 3;
        const int channel = s.getIntValue();
        return (channel >= 1 && channel <= 3) ? channel - 1 : -1;
    }

    void onMsg(const var& v) {
        auto t = v["type"].toString();
        if (t == "state")            applyState(v);
        else if (t == "play")        engine.setPlaying((bool) v["on"]);
        else if (t == "source")      setSource(chIndex(v["ch"]), v["kind"].toString());
        else if (t == "settings")    applySettings(v["ST"]);
        else if (t == "getDevices")  sendDevices();
        else if (t == "ready")       { sendDevices(); if (!isThreadRunning() && plugins.isEmpty()) startThread(); else sendPlugins(); }
        else if (t == "scanPlugins") { if (!isThreadRunning()) startThread(); }
        else if (t == "plugin")      loadPlugin(chIndex(v["ch"]), false, v["name"].toString());
        else if (t == "fxplugin")    loadPlugin(chIndex(v["ch"]), true,  v["name"].toString());
        else if (t == "openPlugin")  openEditor(chIndex(v["ch"]), v["slot"].toString() == "fx");
        else if (t == "youtube")     openYouTube();
    }

    // ---- state dari UI -> engine
    void applyState(const var& v) {
        static const char* ids[] = { "1", "2", "3", "music" };
        auto c = v["S"]["c"]; auto f = v["S"]["f"]; MixParams m;
        for (int i = 0; i < 4; ++i) {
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
            auto ft = s["fxtype"].toString(); p.fxtype = ft == "room" ? 1 : ft == "echo" ? 2 : ft == "dangdut" ? 3 : 0;
        }
        m.masterL = (float)(double) f["masterL"]; m.masterR = (float)(double) f["masterR"]; m.talking = (bool) v["talking"];
        engine.setParams(m);
    }

    void setSource(int i, const String& kind) {
        if (i < 0 || i >= 4) return;
        if (kind == "file") {
            chooser = std::make_unique<FileChooser>("Pilih file audio", File(), "*.wav;*.mp3;*.flac;*.ogg;*.m4a;*.aiff");
            chooser->launchAsync(FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                [this, i](const FileChooser& fc) { auto f = fc.getResult(); if (f.existsAsFile()) { engine.setFile(i, f); say("File: " + f.getFileName()); } });
            return;
        }
        engine.strips[i].src = kind == "mic" ? Strip::Mic : kind == "cable" ? Strip::Cable : kind == "demo" ? Strip::Demo : Strip::Off;
    }

    // ---- YouTube: jendela Chrome/Edge sendiri (mode gelap) di separuh kiri, VoxMix digeser ke separuh kanan
    void openYouTube() {
        Rectangle<int> area(0, 0, 1280, 720);
        if (auto* d = Desktop::getInstance().getDisplays().getPrimaryDisplay()) area = d->userArea;
        const int half = area.getWidth() / 2;
        if (auto* w = getTopLevelComponent()) w->setBounds(area.getX() + half, area.getY(), area.getWidth() - half, area.getHeight());

        Array<File> cands;
        auto pf = File::getSpecialLocation(File::globalApplicationsDirectory);
        auto local = File::getSpecialLocation(File::userApplicationDataDirectory).getParentDirectory().getChildFile("Local");
        cands.add(pf.getChildFile("Google/Chrome/Application/chrome.exe"));
       #if JUCE_WINDOWS
        auto pf86 = File::getSpecialLocation(File::globalApplicationsDirectoryX86);
        cands.add(pf86.getChildFile("Google/Chrome/Application/chrome.exe"));
       #endif
        cands.add(local.getChildFile("Google/Chrome/Application/chrome.exe"));
       #if JUCE_WINDOWS
        cands.add(pf86.getChildFile("Microsoft/Edge/Application/msedge.exe"));
       #endif
        cands.add(pf.getChildFile("Microsoft/Edge/Application/msedge.exe"));

        for (auto& exe : cands) {
            if (!exe.existsAsFile()) continue;
            StringArray args; args.add(exe.getFullPathName());
            args.add("--app=https://www.youtube.com");
            args.add("--user-data-dir=" + dataDir().getChildFile("YouTube").getFullPathName());   // profil sendiri: mode gelap + posisi jendela pasti jalan
            args.add("--window-position=" + String(area.getX()) + "," + String(area.getY()));
            args.add("--window-size=" + String(half) + "," + String(area.getHeight()));
            args.add("--force-dark-mode"); args.add("--no-first-run"); args.add("--no-default-browser-check");
            ytProc = std::make_unique<ChildProcess>();
            if (ytProc->start(args, 0)) return say("YouTube dibuka di kiri");
        }
        URL("https://www.youtube.com").launchInDefaultBrowser();
        say("Chrome/Edge tidak ditemukan, dibuka di browser biasa");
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
    void applySettings(const var& st) {
        if (!st.isObject()) return;
        auto inV = st["inV"].toString(), inM = st["inM"].toString(), out = st["out"].toString();
        if (auto* ty = mainMgr.getCurrentDeviceTypeObject()) {   // kosong = pakai default Windows
            const auto inputs = ty->getDeviceNames(true);
            const auto outputs = ty->getDeviceNames(false);
            const int defaultInput = ty->getDefaultDeviceIndex(true);
            const int defaultOutput = ty->getDefaultDeviceIndex(false);
            if (inV.isEmpty() && isPositiveAndBelow(defaultInput, inputs.size())) inV = inputs[defaultInput];
            if (out.isEmpty() && isPositiveAndBelow(defaultOutput, outputs.size())) out = outputs[defaultOutput];
        }
        int bs = (int) st.getProperty("lat", 2); static const int sizes[] = { 64, 128, 256, 512, 1024 };
        auto setup = mainMgr.getAudioDeviceSetup();
        setup.inputDeviceName = inV; setup.outputDeviceName = out; setup.bufferSize = sizes[jlimit(0, 4, bs)];
        setup.useDefaultInputChannels = true; setup.useDefaultOutputChannels = true;
        if (setup.inputDeviceName != lastIn || setup.outputDeviceName != lastOut || setup.bufferSize != lastBuf) {
            auto err = mainMgr.setAudioDeviceSetup(setup, true);
            if (err.isNotEmpty()) say("Perangkat: " + err);
            lastIn = inV; lastOut = out; lastBuf = setup.bufferSize;
        }
        if (inM != lastCable) {
            if (inM.isEmpty()) cableMgr.closeAudioDevice();   // belum ada Stereo Mix / VB-Cable: musik senyap
            else {
                auto cs = cableMgr.getAudioDeviceSetup(); cs.inputDeviceName = inM; cs.outputDeviceName = {};
                cs.useDefaultInputChannels = true; cs.useDefaultOutputChannels = false;
                auto err = cableMgr.setAudioDeviceSetup(cs, true); if (err.isNotEmpty()) say("VB-Cable: " + err);
            }
            lastCable = inM;
        }
    }

    // ---- plugin VST3
    void run() override {   // thread: pindai plugin
        KnownPluginList list;
        for (auto* f : pluginFmt.getFormats()) {
            PluginDirectoryScanner sc(list, *f, f->getDefaultLocationsToSearch(), true, File());
            String n; while (!threadShouldExit() && sc.scanNextFile(true, n)) {}
        }
        auto types = list.getTypes();
        MessageManager::callAsync([this, types] { plugins = types; sendPlugins(); });
    }
    void sendPlugins() {
        auto* o = new DynamicObject(); o->setProperty("type", "plugins"); Array<var> l;
        for (auto& d : plugins) l.add(d.name);
        o->setProperty("list", l); emit(o);
    }
    void loadPlugin(int i, bool fxSlot, const String& name) {
        if (i < 0 || i >= 4) return;
        auto& slot = fxSlot ? engine.strips[i].fx : engine.strips[i].tone;
        closeEditor(i, fxSlot);
        if (name.isEmpty() || name == "null") { forgetState(key(i, fxSlot)); slotNames.set(key(i, fxSlot), {}); slot.set(nullptr, engine.sr, engine.maxBlock); return; }
        for (auto& d : plugins) if (d.name == name) {
            const String k = key(i, fxSlot);
            pluginFmt.createPluginInstanceAsync(d, engine.sr, engine.maxBlock,
                [this, i, fxSlot, name, k](std::unique_ptr<AudioPluginInstance> p, const String& err) {
                    // Ambil kembali slot dari indeks stabil. Jangan menangkap
                    // variabel referensi lokal (&slot) yang masa hidupnya berakhir
                    // saat fungsi loadPlugin selesai.
                    auto& targetSlot = fxSlot ? engine.strips[i].fx : engine.strips[i].tone;
                    if (p) {
                        restoreState(*p, k, name);
                        slotNames.set(k, name);
                        closeEditor(i, fxSlot);   // editor lama harus tutup sebelum plugin lamanya dibuang
                        targetSlot.set(std::move(p), engine.sr, engine.maxBlock);
                        say("Plugin siap: " + name);
                    } else {
                        say("Plugin gagal: " + err);
                    }
                });
            return;
        }
        say("Plugin tidak ditemukan (pindai ulang)");
    }
    // ---- simpan / pulihkan pengaturan di dalam plugin (knob plugin, preset, dll)
    void savePluginStates() {
        XmlElement root("PLUGINS"); StringArray live;
        for (int i = 0; i < 4; ++i)
            for (int f = 0; f < 2; ++f) {
                auto& slot = f ? engine.strips[i].fx : engine.strips[i].tone;
                if (!slot.p) continue;   // slot hanya diubah dari thread UI; tidak perlu mengunci thread audio (menghindari putus-putus tiap 10 detik)
                MemoryBlock mb; slot.p->getStateInformation(mb);
                auto* e = root.createNewChildElement("SLOT");
                e->setAttribute("key", key(i, f != 0)); e->setAttribute("name", slotNames.getValue(key(i, f != 0), slot.p->getName()));
                e->setAttribute("data", mb.toBase64Encoding());
                live.add(key(i, f != 0));
            }
        if (savedPlugins)   // simpan juga yang belum sempat dimuat (agar tidak hilang)
            for (auto* e : savedPlugins->getChildIterator())
                if (!live.contains(e->getStringAttribute("key"))) root.addChildElement(new XmlElement(*e));
        root.writeTo(dataDir().getChildFile("plugins.xml"));
    }
    void restoreState(AudioPluginInstance& p, const String& k, const String& name) {
        if (!savedPlugins) return;
        for (auto* e : savedPlugins->getChildWithTagNameIterator("SLOT"))
            if (e->getStringAttribute("key") == k && e->getStringAttribute("name") == name) {
                MemoryBlock mb;
                if (mb.fromBase64Encoding(e->getStringAttribute("data"))) p.setStateInformation(mb.getData(), (int) mb.getSize());
                savedPlugins->removeChildElement(e, true);
                return;
            }
        forgetState(k);   // plugin lain di slot ini: buang state lama
    }
    void forgetState(const String& k) {
        if (!savedPlugins) return;
        for (auto* e : savedPlugins->getChildWithTagNameIterator("SLOT"))
            if (e->getStringAttribute("key") == k) { savedPlugins->removeChildElement(e, true); return; }
    }

    void closeEditor(int i, bool fxSlot) { for (int k = windows.size(); --k >= 0;) if (windows[k]->getName() == key(i, fxSlot)) windows.remove(k); }
    static String key(int i, bool fxSlot) { return String(i) + (fxSlot ? "fx" : "tone"); }
    void openEditor(int i, bool fxSlot) {
        if (i < 0 || i >= 4) return;
        const String wk = key(i, fxSlot);
        // Jendela sudah terbuka: cukup tampilkan di depan. createEditorIfNeeded() mengembalikan
        // editor yang SAMA; menutup jendela sesudahnya akan menghapus editor itu (crash).
        for (auto* w : windows) if (w->getName() == wk) { w->toFront(true); return; }
        // Slot hanya diubah dari thread UI (thread ini), jadi tidak perlu mengunci thread audio.
        auto& slot = fxSlot ? engine.strips[i].fx : engine.strips[i].tone;
        if (!slot.p || !slot.p->hasEditor()) return say("Plugin ini tidak punya jendela");
        auto* editor = slot.p->createEditorIfNeeded();
        if (editor == nullptr) return say("Jendela plugin tidak dapat dibuat");
        windows.add(new PluginWindow(editor, wk, [this, i, fxSlot] { closeEditor(i, fxSlot); }));
    }

    // ---- meter ke UI
    void timerCallback() override {
        if (++tick % 60 == 0)   // tiap ~2 detik cek perangkat yang dicolok/dicabut
            if (auto* ty = mainMgr.getCurrentDeviceTypeObject()) {
                ty->scanForDevices();
                auto sig = ty->getDeviceNames(true).joinIntoString("|") + "#" + ty->getDeviceNames(false).joinIntoString("|");
                if (sig != lastSig) { lastSig = sig; sendDevices(); }
            }
        if (tick % 300 == 0) savePluginStates();
        auto* o = new DynamicObject(); o->setProperty("type", "meters");
        o->setProperty("l", Decibels::gainToDecibels(engine.peakL.exchange(0), -99.f));
        o->setProperty("r", Decibels::gainToDecibels(engine.peakR.exchange(0), -99.f)); emit(o);
    }

    Engine engine; AudioDeviceManager mainMgr, cableMgr; AudioPluginFormatManager pluginFmt;
    Array<PluginDescription> plugins; OwnedArray<PluginWindow> windows; std::unique_ptr<FileChooser> chooser;
    String lastIn, lastOut, lastCable; int lastBuf = 0; std::unique_ptr<ChildProcess> ytProc;
    String lastSig; int tick = 0; std::unique_ptr<XmlElement> savedPlugins; StringPairArray slotNames;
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
