#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
using namespace juce;

// Parameter satu channel (disalin dari state UI)
struct StripParams {
    float gain=0,pan=0,high=0,mid=0,low=0,comp=-40,gate=-60,rtime=1.8f,delay=420,fxmix=60,level=75,fader=0;
    bool pad=false,mute=false,solo=false,pfl=false,chon=true,eqon=true,compon=false,gateon=false,fxon=true,hpf=false;
    int fxtype=0; // 0 hall, 1 room, 2 echo
    float e7[7]={0,0,0,0,0,0,0}; bool e7on=true;   // EQ 7 band: 63, 160, 400, 1k, 2.5k, 6.3k, 16k Hz (dB)
};
struct MixParams { StripParams s[4]; float masterL=0,masterR=0; bool talking=false; };

// Satu slot plugin VST3 (tone atau efek)
struct PluginSlot {
    CriticalSection cs; std::unique_ptr<AudioPluginInstance> p;
    void set(std::unique_ptr<AudioPluginInstance> np, double sr, int bs) {
        if (np) { np->setPlayConfigDetails(2,2,sr,bs); np->prepareToPlay(sr,bs); }
        const ScopedLock l(cs); p = std::move(np);
    }
    void prepare(double sr,int bs){ const ScopedLock l(cs); if(p){p->setPlayConfigDetails(2,2,sr,bs);p->prepareToPlay(sr,bs);} }
    bool process(AudioBuffer<float>& b) {
        const ScopedTryLock l(cs); if(!l.isLocked()||!p) return false;
        MidiBuffer m; p->processBlock(b,m); return true;
    }
};

// Ambil audio dari perangkat kedua (VB-Cable) lewat FIFO
struct InputTap : AudioIODeviceCallback {
    AbstractFifo fifo{16384}; AudioBuffer<float> ring{2,16384};
    void audioDeviceAboutToStart(AudioIODevice*) override { fifo.reset(); }
    void audioDeviceStopped() override {}
    void audioDeviceIOCallbackWithContext(const float* const* in,int nIn,float* const* out,int nOut,int n,const AudioIODeviceCallbackContext&) override {
        for(int c=0;c<nOut;++c) FloatVectorOperations::clear(out[c],n);
        int s1,n1,s2,n2; fifo.prepareToWrite(n,s1,n1,s2,n2);
        auto put=[&](int dst,int cnt,int off){ for(int c=0;c<2;++c){ if(nIn>0) ring.copyFrom(c,dst,in[jmin(c,nIn-1)]+off,cnt); else ring.clear(c,dst,cnt);} };
        if(n1>0) put(s1,n1,0);
        if(n2>0) put(s2,n2,n1);
        fifo.finishedWrite(n1+n2);
    }
    void pull(AudioBuffer<float>& b,int n) {
        int avail=fifo.getNumReady();
        if(avail>n+2048){ int a,x,c,d; fifo.prepareToRead(avail-n-512,a,x,c,d); fifo.finishedRead(x+d); }
        b.clear(0,n);
        if(fifo.getNumReady()<n) return; // underrun -> hening
        int s1,n1,s2,n2; fifo.prepareToRead(n,s1,n1,s2,n2);
        for(int c=0;c<2;++c){ if(n1>0) b.copyFrom(c,0,ring,c,s1,n1); if(n2>0) b.copyFrom(c,n1,ring,c,s2,n2); }
        fifo.finishedRead(n1+n2);
    }
};

struct Strip {
    enum { Off, Demo, Mic, Cable, File };
    std::atomic<int> src{Demo};
    PluginSlot tone, fx;
    AudioTransportSource transport; std::unique_ptr<AudioFormatReaderSource> fileSrc; CriticalSection fileLock;
    using Filt = dsp::ProcessorDuplicator<dsp::IIR::Filter<float>,dsp::IIR::Coefficients<float>>;
    Filt hp,lo,mi,hi; float cl=999,cm=999,ch=999;
    Filt b7[7]; float c7[7]={999,999,999,999,999,999,999};
    dsp::Compressor<float> comp; Reverb rev; dsp::DelayLine<float> dly{96000};
    float gateG=1,gateEnv=0; double sr=48000; float phase=0; float dlp[2]={0,0};

    void prepare(double s,int bs){
        sr=s; dsp::ProcessSpec sp{s,(uint32)bs,2};
        hp.prepare(sp);lo.prepare(sp);mi.prepare(sp);hi.prepare(sp);comp.prepare(sp);dly.prepare(sp);
        for(auto& f:b7) f.prepare(sp);
        for(auto& x:c7) x=999.f;
        *hp.state=*dsp::IIR::Coefficients<float>::makeHighPass(s,80.0);
        rev.setSampleRate(s); rev.reset(); comp.setRatio(3); comp.setAttack(10); comp.setRelease(120);
        cl=cm=ch=999; transport.prepareToPlay(bs,s);
    }
    void process(const StripParams& p, AudioBuffer<float>& b, AudioBuffer<float>& dry, int n) {
        auto* L=b.getWritePointer(0); auto* R=b.getWritePointer(1);
        float g=Decibels::decibelsToGain(p.gain+(p.pad?-20.f:0.f)); b.applyGain(0,n,g);
        dsp::AudioBlock<float> blk(b); auto sub=blk.getSubBlock(0,(size_t)n); dsp::ProcessContextReplacing<float> ctx(sub);
        if(p.hpf) hp.process(ctx);
        tone.process(b);
        if(p.gateon){ float th=Decibels::decibelsToGain(p.gate);
            for(int i=0;i<n;++i){ float a=jmax(std::abs(L[i]),std::abs(R[i])); gateEnv=a>gateEnv?a:gateEnv*0.9995f;
                float target=gateEnv>th?1.f:0.f; gateG+=(target-gateG)*(target>gateG?0.01f:0.001f); L[i]*=gateG;R[i]*=gateG; } }
        if(p.eqon){
            if(cl!=p.low||cm!=p.mid||ch!=p.high){ cl=p.low;cm=p.mid;ch=p.high;
                *lo.state=*dsp::IIR::Coefficients<float>::makeLowShelf(sr,100.0,0.7f,Decibels::decibelsToGain(cl));
                *mi.state=*dsp::IIR::Coefficients<float>::makePeakFilter(sr,2500.0,0.8f,Decibels::decibelsToGain(cm));
                *hi.state=*dsp::IIR::Coefficients<float>::makeHighShelf(sr,12000.0,0.7f,Decibels::decibelsToGain(ch)); }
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
        if(p.fxon){
            float m=p.fxmix/100.f;
            if(fx.p){ for(int c=0;c<2;++c) dry.copyFrom(c,0,b,c,0,n); if(fx.process(b)) for(int c=0;c<2;++c){ b.applyGain(c,0,n,m); b.addFrom(c,0,dry,c,0,n,1.f-m);} }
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
                Reverb::Parameters rp; rp.roomSize=jlimit(0.f,1.f,p.rtime/6.f); rp.damping=0.4f; rp.wetLevel=m*0.4f; rp.dryLevel=1.f; rp.width=1.f;
                rev.setParameters(rp); rev.processStereo(L,R,n);   // reverb juga menutupi ulangan delay -> tebal
            }
            else { Reverb::Parameters rp; rp.roomSize=jlimit(0.f,1.f,p.rtime/6.f*(p.fxtype==1?0.6f:1.f)); rp.damping=0.5f; rp.wetLevel=m*0.33f; rp.dryLevel=1.f; rp.width=1.f; rev.setParameters(rp); rev.processStereo(L,R,n); }
        }
        b.applyGain(p.level/75.f);
    }
};

class Engine : public AudioIODeviceCallback {
public:
    Engine(){ fmt.registerBasicFormats(); strips[3].src=Strip::Cable; }  // channel Musik default dari VB-Cable
    Strip strips[4]; InputTap tap; AudioFormatManager fmt;
    std::atomic<float> peakL{0},peakR{0}; std::atomic<bool> playing{false};
    double sr=48000; int maxBlock=512;
    void setParams(const MixParams& m){ const ScopedLock l(pl); P=m; }

    void setFile(int i,const File& f){
        if(auto* r=fmt.createReaderFor(f)){
            auto s=std::make_unique<AudioFormatReaderSource>(r,true); s->setLooping(true);
            strips[i].transport.stop(); strips[i].transport.setSource(nullptr);
            strips[i].transport.setSource(s.get(),0,nullptr,r->sampleRate);
            { const ScopedLock l(strips[i].fileLock); strips[i].fileSrc=std::move(s); }
            strips[i].src=Strip::File; if(playing) strips[i].transport.start();
        }
    }
    void setPlaying(bool on){ playing=on; for(auto& s:strips){ if(on&&s.fileSrc) s.transport.start(); else s.transport.stop(); } }

    void audioDeviceAboutToStart(AudioIODevice* d) override {
        sr=d->getCurrentSampleRate(); maxBlock=jmax(64,d->getCurrentBufferSizeSamples());
        mix.setSize(2,maxBlock); pflBus.setSize(2,maxBlock); work.setSize(2,maxBlock); dry.setSize(2,maxBlock);
        for(auto& s:strips){ s.prepare(sr,maxBlock); s.tone.prepare(sr,maxBlock); s.fx.prepare(sr,maxBlock); }
    }
    void audioDeviceStopped() override {}
    void audioDeviceIOCallbackWithContext(const float* const* in,int nIn,float* const* out,int nOut,int total,const AudioIODeviceCallbackContext&) override {
        for(int c=0;c<nOut;++c) FloatVectorOperations::clear(out[c],total);
        { const ScopedTryLock l(pl); if(l.isLocked()) cur=P; }
        bool anySolo=false; for(auto& s:cur.s) anySolo|=s.solo;
        for(int off=0; off<total; off+=maxBlock){
            int n=jmin(maxBlock,total-off); mix.clear(); pflBus.clear();
            for(int i=0;i<4;++i){
                auto& p=cur.s[i]; auto& st=strips[i]; work.clear(0,n);
                switch(st.src.load()){
                    case Strip::Mic: if(nIn>0){ auto* x=in[jmin(i,nIn-1)]+off; work.copyFrom(0,0,x,n); work.copyFrom(1,0,x,n);} break;
                    case Strip::Cable: tap.pull(work,n); break;
                    case Strip::Demo: if(playing){ for(int k=0;k<n;++k){ float v=0.05f*std::sin(st.phase); st.phase+=MathConstants<float>::twoPi*(220.f*(i+1))/(float)sr; if(st.phase>MathConstants<float>::twoPi) st.phase-=MathConstants<float>::twoPi; work.setSample(0,k,v);work.setSample(1,k,v);} } break;
                    case Strip::File: { const ScopedTryLock fl(st.fileLock); if(fl.isLocked()&&st.fileSrc){ AudioSourceChannelInfo ci(&work,0,n); st.transport.getNextAudioBlock(ci); } } break;
                    default: break;
                }
                st.process(p,work,dry,n);
                bool active=p.chon&&!p.mute&&(!anySolo||p.solo);
                if(p.pfl) for(int c=0;c<2;++c) pflBus.addFrom(c,0,work,c,0,n);
                if(!active) continue;
                float fg=p.fader<=-60.f?0.f:Decibels::decibelsToGain(p.fader); if(i==3&&cur.talking) fg*=0.18f;
                float a=(jlimit(-100.f,100.f,p.pan)+100.f)/200.f*MathConstants<float>::halfPi;
                mix.addFrom(0,0,work,0,0,n,fg*std::cos(a)*1.4142f); mix.addFrom(1,0,work,1,0,n,fg*std::sin(a)*1.4142f);
            }
            float gl=cur.masterL<=-60?0:Decibels::decibelsToGain(cur.masterL), gr=cur.masterR<=-60?0:Decibels::decibelsToGain(cur.masterR);
            mix.applyGain(0,0,n,gl); mix.applyGain(1,0,n,gr); mix.addFrom(0,0,pflBus,0,0,n); mix.addFrom(1,0,pflBus,1,0,n);
            for(int c=0;c<jmin(2,nOut);++c){ FloatVectorOperations::copy(out[c]+off,mix.getReadPointer(c),n); }
            float mL=mix.getMagnitude(0,0,n), mR=mix.getMagnitude(1,0,n);
            if(mL>peakL.load()) peakL=mL; if(mR>peakR.load()) peakR=mR;
        }
    }
private:
    CriticalSection pl; MixParams P,cur; AudioBuffer<float> mix,pflBus,work,dry;
};
