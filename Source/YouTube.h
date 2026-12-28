#pragma once
#include <juce_gui_extra/juce_gui_extra.h>
using namespace juce;

// Skrip yang dipasang di halaman YouTube: suara <video> dilewatkan ke Web Audio supaya
// fader, mute, pan, tone, EQ 7 band dan talkback VoxMix berlaku. Dipanggil berulang dengan
// parameter terbaru (p), mengembalikan puncak [kiri, kanan] untuk METER.
static const char* const kYouTubeScript = R"JS((function(p){
  var V=window.__vox;
  if(!V){
    var c=new AudioContext({latencyHint:'playback'});
    var bq=function(t,f,q){var n=c.createBiquadFilter();n.type=t;n.frequency.value=Math.min(f,c.sampleRate*0.45);if(q)n.Q.value=q;return n};
    var inp=c.createGain();inp.channelCount=2;inp.channelCountMode='explicit';
    var eq=[bq('lowshelf',100),bq('peaking',2500,0.8),bq('highshelf',12000)];
    var e7=[bq('lowshelf',63),bq('peaking',160,1),bq('peaking',400,1),bq('peaking',1000,1),bq('peaking',2500,1),bq('peaking',6300,1),bq('highshelf',16000)];
    var last=eq.concat(e7).reduce(function(a,n){a.connect(n);return n},inp);
    var sp=c.createChannelSplitter(2),mg=c.createChannelMerger(2),g=[],an=[];
    last.connect(sp);
    for(var i=0;i<2;i++){g[i]=c.createGain();sp.connect(g[i],i);g[i].connect(mg,0,i);an[i]=c.createAnalyser();g[i].connect(an[i])}
    mg.connect(c.destination);
    V=window.__vox={c:c,inp:inp,eq:eq,e7:e7,g:g,an:an,buf:new Float32Array(2048)};
  }
  /* video baru disambung hanya kalau mesin audio sudah jalan, supaya tidak jadi bisu */
  if(V.c.state!='running'){V.c.resume();return [0,0]}
  document.querySelectorAll('video').forEach(function(v){
    if(v.__vox)return;
    try{V.c.createMediaElementSource(v).connect(V.inp);v.__vox=1}catch(e){}
  });
  var to=function(a,x){a.setTargetAtTime(x,V.c.currentTime,0.02)};
  to(V.inp.gain,p.a);
  for(var i=0;i<3;i++)to(V.eq[i].gain,p.eq[i]);
  for(var j=0;j<7;j++)to(V.e7[j].gain,p.e7[j]);
  to(V.g[0].gain,p.l);to(V.g[1].gain,p.r);
  return V.an.map(function(a){a.getFloatTimeDomainData(V.buf);var m=0;for(var k=0;k<V.buf.length;k++)m=Math.max(m,Math.abs(V.buf[k]));return m});
}))JS";

// Mode gelap YouTube disimpan di cookie PREF (bit 0x400 pada f6); pasang sekali lalu muat ulang.
static const char* const kYouTubeDark = R"JS((function(){
  if(!/(^|\.)youtube\.com$/.test(location.hostname))return;
  var m=document.cookie.match(/(?:^|; )PREF=([^;]*)/),q=new URLSearchParams(m?m[1]:''),f=parseInt(q.get('f6')||'0',16);
  if((f&0x400)||sessionStorage.getItem('voxdark'))return;
  sessionStorage.setItem('voxdark','1');
  q.set('f6',(f|0x400).toString(16));
  document.cookie='PREF='+q+';domain=.youtube.com;path=/;max-age=31536000;secure';
  location.reload();
})())JS";

struct YouTubeView : WebBrowserComponent {
    using WebBrowserComponent::WebBrowserComponent;
    void newWindowAttemptingToLoad(const String& url) override { goToURL(url); }   // link "tab baru" tetap di jendela ini

    void pageFinishedLoading(const String& url) override {
        if (!url.contains("youtube.com")) return;
        loaded = true; evaluateJavascript(kYouTubeDark);
    }
    // Muatan pertama bisa dilaporkan "terputus" (kode 9). Jangan tampilkan halaman error bawaan: coba muat lagi.
    bool pageLoadHadNetworkError(const String& info) override {
        if (loaded || waiting) return false;
        waiting = true;
        Component::SafePointer<Component> safe(this);
        Timer::callAfterDelay(2500, [safe, this, info] {
            if (safe == nullptr) return;
            waiting = false;
            if (loaded) return;
            if (++tries <= 3) goToURL("https://www.youtube.com");
            else goToURL("data:text/html,<body style='background:black;color:white;font:18px sans-serif;padding:24px'>"
                         "YouTube gagal dimuat (" + info + "). Cek internet, lalu tutup jendela ini dan buka lagi.</body>");
        });
        return false;
    }
    bool loaded = false, waiting = false; int tries = 0;
};

struct YouTubeWindow : DocumentWindow {
    YouTubeWindow(const File& userData, Rectangle<int> bounds, std::function<void()> onClose)
        : DocumentWindow("YouTube - VoxMix", Colours::black, DocumentWindow::allButtons), cb(std::move(onClose)) {
       #if JUCE_WINDOWS
        _putenv_s("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", "--autoplay-policy=no-user-gesture-required --force-dark-mode");
       #endif
        web = new YouTubeView(WebBrowserComponent::Options{}
            .withBackend(WebBrowserComponent::Options::Backend::webview2)
            .withWinWebView2Options(WebBrowserComponent::Options::WinWebView2{}.withUserDataFolder(userData))
            .withKeepPageLoadedWhenBrowserIsHidden());
        setUsingNativeTitleBar(true); setResizable(true, true);
        setContentOwned(web, false);
        setBounds(bounds.withTrimmedTop(32)); setVisible(true);
        web->goToURL("https://www.youtube.com");
    }
    void closeButtonPressed() override { auto f = cb; MessageManager::callAsync(f); }
    YouTubeView* web = nullptr;   // dimiliki jendela
    std::function<void()> cb;
};
