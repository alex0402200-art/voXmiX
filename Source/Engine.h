#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
using namespace juce;

inline constexpr int kStrips = 2;   // 0 = Mic (channel 1), 1 = Musik

// Parameter satu channel (disalin dari state UI)
struct StripParams {
    float gain=0,pan=0,high=0,mid=0,low=0,comp=-40,gate=-60,rtime=1.8f,delay=420,fxmix=60,level=75,fader=0;
    bool pad=false,mute=false,solo=false,pfl=false,chon=true,eqon=true,compon=false,gateon=false,fxon=true,hpf=false;
    int fxtype=0; // 0 hall, 1 room, 2 echo, 3 reverb+delay, 4 reverb nyes + backing vokal
    float e7[7]={0,0,0,0,0,0,0}; bool e7on=true;   // EQ 7 band: 63, 160, 400, 1k, 2.5k, 6.3k, 16k Hz (dB)
};
struct MixParams { StripParams s[kStrips]; float masterL=0,masterR=0; bool talking=false; };

// Satu slot plugin VST3 (tone atau efek) milik satu channel
struct PluginSlot {
    CriticalSection cs; std::unique_ptr<AudioPluginInstance> p;

    // Plugin harus punya input dan output, dan bisa diatur ke stereo (2 masuk, 2 keluar).
    static bool stereoOk(AudioPluginInstance& pl) {
        if (pl.getBusCount(true) < 1 || pl.getBusCount(false) < 1) return false;   // instrumen / tanpa input tidak dipakai
        auto layout = pl.getBusesLayout();
        layout.getChannelSet(true, 0)  = AudioChannelSet::stereo();
        layout.getChannelSet(false, 0) = AudioChannelSet::stereo();
        return pl.setBusesLayout(layout);
    }
    // Ganti plugin: siapkan yang baru di luar lock, tukar di dalam lock, buang yang lama di luar lock
    // (membuang plugin saat lock dipegang bisa menahan thread audio).
    void set(std::unique_ptr<AudioPluginInstance> np, double sr, int bs) {
        if (np) { np->setPlayConfigDetails(2,2,sr,bs); np->prepareToPlay(sr,bs); }
        std::unique_ptr<AudioPluginInstance> old;
        { const ScopedLock l(cs); old = std::move(p); p = std::move(np); }
        if (old) old->releaseResources();
    }
    void prepare(double sr,int bs){ const ScopedLock l(cs); if(p){p->setPlayConfigDetails(2,2,sr,bs);p->prepareToPlay(sr,bs);} }
    // Proses dan pencampuran wet/dry dilakukan dalam satu lock.
    // Jangan membaca slot.p dari thread audio di luar lock: plugin dapat diganti dari UI.
    bool processWet(AudioBuffer<float>& b, AudioBuffer<float>& dry, int n, float wet) {
        const ScopedTryLock l(cs);
        if (!l.isLocked() || !p) return false;
        for (int c = 0; c < 2; ++c) dry.copyFrom(c, 0, b, c, 0, n);
        MidiBuffer midi;
        // Buffer kerja berukuran maxBlock, tetapi hanya n sampel pertama yang valid.
        // Beri plugin "jendela" n sampel saja agar tidak memproses sisa data lama.
        AudioBuffer<float> view(b.getArrayOfWritePointers(), b.getNumChannels(), n);
        p->processBlock(view, midi);
        wet = jlimit(0.0f, 1.0f, wet);
        for (int c = 0; c < 2; ++c) {
            b.applyGain(c, 0, n, wet);
            b.addFrom(c, 0, dry, c, 0, n, 1.0f - wet);
        }
        return true;
    }
};

// Nada naik satu oktaf TANPA mengubah warna suara (metode PSOLA), supaya tidak seperti chipmunk:
// potongan sepanjang dua getaran suara asli disusun ulang dua kali lebih rapat.
struct OctaveUp {
    static constexpr int size = 16384, mask = size - 1;
    float in[size] = {}, out[size] = {}, dec[1024] = {};
    int marks[64] = {}; int nMarks = 0, head = 0;
    int now = 0, synth = 0, lastMark = 0, tMax = 600, tMin = 96, latency = 1200, hop = 480, step = 4;
    int decPos = 0, decCount = 0, sinceDetect = 0; float decSum = 0; float period = 240; bool voiced = false;
    void prepare(double sr) {
        step = jlimit(1, 16, roundToInt(sr / 12000.0));
        tMax = jmin(2400, (int) (sr / 80.0)); tMin = (int) (sr / 500.0);
        latency = 2 * tMax; hop = (int) (sr * 0.01); reset();
    }
    void reset() {
        std::fill(in, in + size, 0.f); std::fill(out, out + size, 0.f); std::fill(dec, dec + 1024, 0.f);
        now = 0; synth = 0; lastMark = 0; nMarks = head = 0; decPos = decCount = sinceDetect = 0; decSum = 0;
        period = (float) tMax * 0.4f; voiced = false;
    }
    // Cari panjang satu getaran (algoritma YIN) pada sinyal yang diperkecil
    void detect() {
        const int lo = jmax(2, tMin / step), hi = jmin(200, tMax / step), W = 384;
        float x[600], d[201];
        for (int i = 0; i < W + hi; ++i) x[i] = dec[(decPos - (W + hi) + i + 2048) & 1023];
        float energy = 0; for (int i = hi; i < W + hi; ++i) energy += x[i] * x[i];
        voiced = false;
        if (energy / (float) W < 1.0e-6f) return;
        float sum = 0; d[0] = 1;
        for (int lag = 1; lag <= hi; ++lag) {
            float e = 0;
            for (int i = 0; i < W; ++i) { const float q = x[i + hi] - x[i + hi - lag]; e += q * q; }
            sum += e; d[lag] = sum > 0 ? e * (float) lag / sum : 1.f;
        }
        for (int lag = lo; lag < hi; ++lag)
            if (d[lag] < 0.2f) {
                while (lag + 1 < hi && d[lag + 1] < d[lag]) ++lag;
                const float a = d[lag - 1], b = d[lag], c = d[lag + 1], den = a - 2 * b + c;
                const float frac = den != 0 ? jlimit(-0.5f, 0.5f, 0.5f * (a - c) / den) : 0.f;
                period = jlimit((float) tMin, (float) tMax, ((float) lag + frac) * (float) step); voiced = true; return;
            }
    }
    // Penanda tiap getaran: posisi yang bentuk gelombangnya paling mirip dengan penanda sebelumnya
    void addMarks() {
        const int T = (int) period, reach = T / 5;
        if (now - lastMark > 4 * tMax) lastMark = now - 2 * tMax;
        while (lastMark + T + reach + T / 2 < now) {
            int best = lastMark + T;
            if (voiced) {
                float bestScore = -1.0e30f;
                for (int c = lastMark + T - reach; c <= lastMark + T + reach; ++c) {
                    float xy = 0, yy = 1.0e-9f;
                    for (int j = -T / 2; j < T / 2; j += 3) { const float y = in[(c + j) & mask]; xy += in[(lastMark + j) & mask] * y; yy += y * y; }
                    const float score = xy / std::sqrt(yy);
                    if (score > bestScore) { bestScore = score; best = c; }
                }
            }
            lastMark = best; marks[head] = best; head = (head + 1) & 63; nMarks = jmin(nMarks + 1, 64);
        }
    }
    void addGrains() {
        const int T = jmax(tMin, (int) period);
        while (synth <= now - latency + T) {
            int src = synth, dist = 1 << 30;
            for (int i = 0; i < nMarks; ++i) {
                const int m = marks[(head - 1 - i + 128) & 63], d = std::abs(m - synth);
                if (d < dist && m + T <= now) { dist = d; src = m; }
            }
            const float g = voiced ? 0.75f : 0.5f;
            for (int j = -T; j < T; ++j) {
                const float w = 0.5f + 0.5f * std::cos(MathConstants<float>::pi * (float) j / (float) T);
                if (synth + j >= now - latency) out[(synth + j) & mask] += g * w * in[(src + j) & mask];
            }
            synth += voiced ? T / 2 : T;   // suara bernada: dua kali lebih rapat; desis/konsonan: apa adanya
        }
    }
    float process(float x) {
        in[now & mask] = x;
        decSum += x;
        if (++decCount >= step) { dec[decPos] = decSum / (float) step; decPos = (decPos + 1) & 1023; decCount = 0; decSum = 0; }
        if (++sinceDetect >= hop) { sinceDetect = 0; detect(); }
        ++now;
        addMarks(); addGrains();
        float y = 0;
        if (now > latency) { auto& o = out[(now - latency - 1) & mask]; y = o; o = 0; }
        if (now > (1 << 29)) reset();
        return y;
    }
};

struct Strip {
    enum { Off, Mic };
    std::atomic<int> src{Off};
    PluginSlot tone, fx;
    using Filt = dsp::ProcessorDuplicator<dsp::IIR::Filter<float>,dsp::IIR::Coefficients<float>>;
    Filt hp,lo,mi,hi; float cl=999,cm=999,ch=999;
    Filt b7[7]; float c7[7]={999,999,999,999,999,999,999};
    dsp::Compressor<float> comp; Reverb rev; dsp::DelayLine<float> dly{96000};
    float gateG=1,gateEnv=0; double sr=48000; float dlp[2]={0,0}; int lastFx=-1;
    OctaveUp backing; float wetLow[2]={0,0};

    void prepare(double s,int bs){
        sr=s; dsp::ProcessSpec sp{s,(uint32)bs,2};
        hp.prepare(sp);lo.prepare(sp);mi.prepare(sp);hi.prepare(sp);comp.prepare(sp);dly.prepare(sp);
        for(auto& f:b7) f.prepare(sp);
        for(auto& x:c7) x=999.f;
        *hp.state=*dsp::IIR::Coefficients<float>::makeHighPass(s,80.0);
        rev.setSampleRate(s); rev.reset(); comp.setRatio(3); comp.setAttack(10); comp.setRelease(120);
        cl=cm=ch=999; backing.prepare(s); lastFx=-1;
    }
    void process(const StripParams& p, AudioBuffer<float>& b, AudioBuffer<float>& dry, int n) {
        auto* L=b.getWritePointer(0); auto* R=b.getWritePointer(1);
        float g=Decibels::decibelsToGain(p.gain+(p.pad?-20.f:0.f)); b.applyGain(0,n,g);
        dsp::AudioBlock<float> blk(b); auto sub=blk.getSubBlock(0,(size_t)n); dsp::ProcessContextReplacing<float> ctx(sub);
        if(p.hpf) hp.process(ctx);
        // Tone VST3 diproses penuh (100% wet) memakai mekanisme lock PluginSlot.
        // PluginSlot tidak memiliki method process(); gunakan processWet().
        tone.processWet(b, dry, n, 1.0f);
        if(p.gateon){ float th=Decibels::decibelsToGain(p.gate);
            for(int i=0;i<n;++i){ float a=jmax(std::abs(L[i]),std::abs(R[i])); gateEnv=a>gateEnv?a:gateEnv*0.9995f;
                float target=gateEnv>th?1.f:0.f; gateG+=(target-gateG)*(target>gateG?0.01f:0.001f); L[i]*=gateG;R[i]*=gateG; } }
        if(p.eqon){
            if(cl!=p.low||cm!=p.mid||ch!=p.high){ cl=p.low;cm=p.mid;ch=p.high;
                *lo.state=*dsp::IIR::Coefficients<float>::makeLowShelf(sr,100.0,0.7f,Decibels::decibelsToGain(cl));
                *mi.state=*dsp::IIR::Coefficients<float>::makePeakFilter(sr,2500.0,0.8f,Decibels::decibelsToGain(cm));
                *hi.state=*dsp::IIR::Coefficients<float>::makeHighShelf(sr,jmin(12000.0,sr*0.45),0.7f,Decibels::decibelsToGain(ch)); }
            lo.process(ctx);mi.process(ctx);hi.process(ctx); }
        if(p.e7on){   // EQ 7 band (popup di UI), per channel
            static const double f7[7]={63.0,160.0,400.0,1000.0,2500.0,6300.0,16000.0};
            for(int k=0;k<7;++k){
                if(c7[k]!=p.e7[k]){ c7[k]=p.e7[k];
                    const double fr=jmin(f7[k],sr*0.45); const float gn=Decibels::decibelsToGain(c7[k]);
                    if(k==0)      *b7[k].state=*dsp::IIR::Coefficients<float>::makeLowShelf(sr,fr,0.7f,gn);
                    else if(k==6) *b7[k].state=*dsp::IIR::Coefficients<float>::makeHighShelf(sr,fr,0.7f,gn);
                    else          *b7[k].state=*dsp::IIR::Coefficients<float>::makePeakFilter(sr,fr,1.0f,gn); }
                b7[k].process(ctx); } }
        if(p.compon){ comp.setThreshold(p.comp); comp.process(ctx); }
        const float m=p.fxmix/100.f;
        const bool plug = p.fxon && fx.processWet(b, dry, n, m);
        const int mode = !p.fxon ? -1 : plug ? 100 : p.fxtype;
        if(mode!=lastFx){ lastFx=mode; dly.reset(); rev.reset(); backing.reset(); dlp[0]=dlp[1]=wetLow[0]=wetLow[1]=0; }
        if(p.fxon){
            if (plug) {
                // Plugin FX sudah memproses sinyal dan mencampur wet/dry.
            }
            else if(p.fxtype==2){ float d=jlimit(1.f,90000.f,p.delay*(float)sr/1000.f); dly.setDelay(d);
                for(int i=0;i<n;++i) for(int c=0;c<2;++c){ float x=b.getSample(c,i), w=dly.popSample(c,d); dly.pushSample(c,x+w*0.4f); b.setSample(c,i,x+w*m*0.6f); } }
            else if(p.fxtype==3){   // Reverb + Delay: tebal, 'nyes', ulangan beberapa tap lalu hilang
                float d=jlimit(1.f,90000.f,p.delay*(float)sr/1000.f); dly.setDelay(d);
                const float fb=0.58f, damp=0.4f;   // fb = sisa tiap ulangan; damp = tiap ulangan makin redup
                for(int i=0;i<n;++i) for(int c=0;c<2;++c){
                    float x=b.getSample(c,i), w=dly.popSample(c,d);
                    dlp[c]+=damp*(w-dlp[c]);
                    dly.pushSample(c,x+dlp[c]*fb);
                    b.setSample(c,i,x+w*m*0.85f); }
                Reverb::Parameters rp; rp.roomSize=jlimit(0.f,1.f,p.rtime/6.f); rp.damping=0.4f; rp.wetLevel=m*0.4f; rp.dryLevel=0.5f; rp.width=1.f;
                rev.setParameters(rp); rev.processStereo(L,R,n);   // reverb juga menutupi ulangan delay -> tebal
            }
            else if(p.fxtype==4){   // Reverb 'nyes' terang + backing vokal satu oktaf di atas
                const float vol=jlimit(0.f,1.f,p.delay/1000.f);              // knob Delay = volume backing
                for(int i=0;i<n;++i){ const float v=backing.process((L[i]+R[i])*0.5f)*vol; L[i]+=v; R[i]+=v; }
                const float pre=0.025f*(float)sr; dly.setDelay(pre);         // jeda 25 ms sebelum gema
                for(int i=0;i<n;++i) for(int c=0;c<2;++c){ dly.pushSample(c,b.getSample(c,i)); dry.setSample(c,i,dly.popSample(c,pre)); }
                Reverb::Parameters rp; rp.roomSize=jlimit(0.f,1.f,0.5f+p.rtime/6.f*0.45f); rp.damping=0.12f; rp.wetLevel=m*0.45f; rp.dryLevel=0.f; rp.width=1.f;
                rev.setParameters(rp); rev.processStereo(dry.getWritePointer(0),dry.getWritePointer(1),n);
                const float k=1.f-std::exp(-MathConstants<float>::twoPi*300.f/(float)sr);   // buang dengung di gema
                for(int c=0;c<2;++c){ const float* wet=dry.getReadPointer(c); float* out=b.getWritePointer(c);
                    for(int i=0;i<n;++i){ wetLow[c]+=k*(wet[i]-wetLow[c]); out[i]+=wet[i]-wetLow[c]; } }
            }
            else { Reverb::Parameters rp; rp.roomSize=jlimit(0.f,1.f,p.rtime/6.f*(p.fxtype==1?0.6f:1.f)); rp.damping=0.5f; rp.wetLevel=m*0.33f; rp.dryLevel=0.5f; rp.width=1.f; rev.setParameters(rp); rev.processStereo(L,R,n); }
        }
        b.applyGain(p.level/75.f);
    }
};

class Engine : public AudioIODeviceCallback {
public:
    Strip strips[kStrips];   // strip 1 (Musik) kosong di sini: lagunya diatur di jendela YouTube
    std::atomic<float> peakL{0},peakR{0};
    std::atomic<uint32> calls{0};   // untuk memastikan perangkat benar-benar jalan
    double sr=48000; int maxBlock=512;
    void setParams(const MixParams& m){ const ScopedLock l(pl); P=m; }

    void audioDeviceAboutToStart(AudioIODevice* d) override {
        sr=d->getCurrentSampleRate(); maxBlock=jmax(64,d->getCurrentBufferSizeSamples());
        mix.setSize(2,maxBlock); pflBus.setSize(2,maxBlock); work.setSize(2,maxBlock); dry.setSize(2,maxBlock);
        for(auto& s:strips){ s.prepare(sr,maxBlock); s.tone.prepare(sr,maxBlock); s.fx.prepare(sr,maxBlock); }
    }
    void audioDeviceStopped() override {}
    void audioDeviceIOCallbackWithContext(const float* const* in,int nIn,float* const* out,int nOut,int total,const AudioIODeviceCallbackContext&) override {
        for (int c = 0; c < nOut; ++c)
            if (out[c] != nullptr) FloatVectorOperations::clear(out[c], total);
        ++calls;
        { const ScopedTryLock l(pl); if(l.isLocked()) cur=P; }
        bool anySolo=false; for(auto& s:cur.s) anySolo|=s.solo;
        bool anyPfl=false; for(auto& s:cur.s) anyPfl|=s.pfl;
        for(int off=0; off<total; off+=maxBlock){
            int n=jmin(maxBlock,total-off); mix.clear(); pflBus.clear();
            for(int i=0;i<kStrips;++i){
                auto& p=cur.s[i]; auto& st=strips[i];
                // Bersihkan kedua channel setiap blok agar sumber mono/off tidak
                // meninggalkan sampel channel kanan dari blok sebelumnya.
                work.clear(0, 0, n); work.clear(1, 0, n);
                switch(st.src.load()){
                    case Strip::Mic: {
                        // Pakai input yang ada sinyalnya (mic bisa dicolok di input 1 atau 2)
                        const int inputChannel = pickMic(in, nIn, off, n);
                        if (inputChannel >= 0 && in[inputChannel] != nullptr) {
                            const auto* x = in[inputChannel] + off;
                            work.copyFrom(0, 0, x, n);
                            work.copyFrom(1, 0, x, n);
                        }
                        break;
                    }
                    default: break;
                }
                st.process(p,work,dry,n);
                bool active=p.chon&&!p.mute&&(!anySolo||p.solo);
                if(p.pfl) for(int c=0;c<2;++c) pflBus.addFrom(c,0,work,c,0,n);
                if(!active) continue;
                float fg=p.fader<=-60.f?0.f:Decibels::decibelsToGain(p.fader); if(i==1&&cur.talking) fg*=0.18f;   // talkback menurunkan channel Musik
                float a=(jlimit(-100.f,100.f,p.pan)+100.f)/200.f*MathConstants<float>::halfPi;
                mix.addFrom(0,0,work,0,0,n,fg*std::cos(a)*1.4142f); mix.addFrom(1,0,work,1,0,n,fg*std::sin(a)*1.4142f);
            }
            float gl=cur.masterL<=-60?0:Decibels::decibelsToGain(cur.masterL), gr=cur.masterR<=-60?0:Decibels::decibelsToGain(cur.masterR);
            mix.applyGain(0,0,n,gl); mix.applyGain(1,0,n,gr);
            if(anyPfl){ mix.makeCopyOf(pflBus, true); }   // PFL: hanya channel yang dipantau, sebelum fader
            for (int c = 0; c < jmin(2, nOut); ++c)
                if (out[c] != nullptr)
                    FloatVectorOperations::copy(out[c] + off, mix.getReadPointer(c), n);
            float mL=mix.getMagnitude(0,0,n), mR=mix.getMagnitude(1,0,n);
            if(mL>peakL.load()) peakL=mL; if(mR>peakR.load()) peakR=mR;
        }
    }
private:
    float micEnv[2]={0,0}; int micCh=0;
    int pickMic(const float* const* in,int nIn,int off,int n) {
        if (nIn <= 0) return -1;
        if (nIn < 2) return 0;
        for (int c = 0; c < 2; ++c) {
            float pk = 0;
            if (in[c] != nullptr) { auto r = FloatVectorOperations::findMinAndMax(in[c] + off, n); pk = jmax(-r.getStart(), r.getEnd()); }
            micEnv[c] = jmax(pk, micEnv[c] * 0.99f);
        }
        // pindah hanya kalau input lain jauh lebih keras, supaya tidak bolak-balik
        const int other = 1 - micCh;
        if (micEnv[other] > 0.01f && micEnv[other] > micEnv[micCh] * 4.0f) micCh = other;
        return micCh;
    }
    CriticalSection pl; MixParams P,cur; AudioBuffer<float> mix,pflBus,work,dry;
};
