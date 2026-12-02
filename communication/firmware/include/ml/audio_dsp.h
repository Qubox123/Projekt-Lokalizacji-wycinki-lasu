#pragma once
#include <cstdint>
#include "feature_config.h"
#include <algorithm>
#include <cmath>
#include <cstring>

// Chainsaw detector DSP (from chainsaw_adc_firmware r3, verified against the Python
// training pipeline on raw ADC recordings from this board). Header-only, pure C++:
// no Arduino/ESP-IDF dependency, so it builds in tests_native as well.
// Input: PCM16 at 16 kHz in blocks of CS_STREAM_HOP (0.5 s). Inputs use a signed full scale of 1.0.
class AudioFeatures {
public:
    AudioFeatures();
    void reset();
    // One contiguous hop (8000 samples). Returns true once a 1 s window exists.
    bool push(const int16_t *pcm, float gain = 1.0f);
    void quantize(int8_t *out, float scale, int zero_point);
    void update_noise(float probability);
    float rms_dbfs() const;
    bool finite() const;
    const float *mel_data() const { return &mel_[0][0]; }
    const float *noise_data() const { return noise_; }
private:
    void frame(int index);
    float audio_[CS_WINDOW_SAMPLES]{};
    float mel_[CS_N_FRAMES][CS_N_MELS]{};
    float noise_[CS_N_MELS]{}, mean_[CS_N_MELS]{};
    float hann_[CS_N_FFT]{}, tw_re_[CS_N_FFT/2]{}, tw_im_[CS_N_FFT/2]{};
    float re_[CS_N_FFT/2]{}, im_[CS_N_FFT/2]{}, power_[CS_N_FFT/2+1]{};
    float z1_=0, z2_=0;
    int hops_=0;
    bool hp_ready_=false, noise_ready_=false;
};

class AlarmDecision {
public:
    void reset() { bits_=0; }
    bool push(float p, float threshold) {
        bits_=((bits_<<1) | (p>=threshold ? 1u:0u)) & 7u;
        return ((bits_&1u)!=0)+((bits_&2u)!=0)+((bits_&4u)!=0)>=2;
    }
private:
    unsigned bits_=0;
};

static_assert(CS_WINDOW_SAMPLES==16000 && CS_STREAM_HOP==8000);
static_assert(CS_N_FFT==512 && CS_HOP==320 && CS_N_FRAMES==49 && CS_N_MELS==40);
static_assert(CS_STREAM_HOP%CS_HOP==0);

inline AudioFeatures::AudioFeatures() {
    constexpr double pi=3.14159265358979323846;
    for(int i=0;i<CS_N_FFT;++i) hann_[i]=float(0.5-0.5*std::cos(2*pi*i/CS_N_FFT));
    for(int i=0;i<CS_N_FFT/2;++i) {
        tw_re_[i]=float(std::cos(2*pi*i/CS_N_FFT));
        tw_im_[i]=float(-std::sin(2*pi*i/CS_N_FFT));
    }
    reset();
}
inline void AudioFeatures::reset() {
    std::memset(audio_,0,sizeof(audio_));
    std::memset(mel_,0,sizeof(mel_));
    std::memset(noise_,0,sizeof(noise_));
    z1_=z2_=0; hops_=0; hp_ready_=noise_ready_=false;
}
inline bool AudioFeatures::push(const int16_t *pcm,float gain) {
    if(hops_) std::memmove(audio_,audio_+CS_STREAM_HOP,CS_STREAM_HOP*sizeof(float));
    const int offset=CS_STREAM_HOP;
    for(int i=0;i<CS_STREAM_HOP;++i) {
        const float x=float(pcm[i])/32768.0f*gain;
        // Initialize the filter at DC equilibrium: no artificial turn-on click.
        if(!hp_ready_) {
            z1_=-cs_highpass_coef[0]*x;
            z2_=cs_highpass_coef[2]*x;
            hp_ready_=true;
        }
        const float y=cs_highpass_coef[0]*x+z1_;
        z1_=cs_highpass_coef[1]*x-cs_highpass_coef[3]*y+z2_;
        z2_=cs_highpass_coef[2]*x-cs_highpass_coef[4]*y;
        audio_[offset+i]=y;
    }
    if(++hops_<2) return false;
    constexpr int moved=CS_STREAM_HOP/CS_HOP;
    constexpr int kept=CS_N_FRAMES-moved;
    if(hops_>2) std::memmove(mel_,mel_+moved,kept*sizeof(mel_[0]));
    for(int i=hops_==2 ? 0:kept;i<CS_N_FRAMES;++i) frame(i);
    std::fill(mean_,mean_+CS_N_MELS,0.0f);
    for(int f=0;f<CS_N_FRAMES;++f)
        for(int m=0;m<CS_N_MELS;++m) mean_[m]+=mel_[f][m]/CS_N_FRAMES;
    // Matches infer.py: the first full window initializes the noise estimate.
    if(!noise_ready_) {
        std::copy(mean_,mean_+CS_N_MELS,noise_); noise_ready_=true;
    }
    return true;
}
inline void AudioFeatures::frame(int index) {
    // Real FFT512 via one complex FFT256: pack even/odd samples as real/imag.
    // This reduces the FFT butterflies from 2304 to 1024 per frame.
    constexpr int complex_size=CS_N_FFT/2;
    for(int i=0;i<complex_size;++i) {
        re_[i]=audio_[index*CS_HOP+2*i]*hann_[2*i];
        im_[i]=audio_[index*CS_HOP+2*i+1]*hann_[2*i+1];
    }
    for(unsigned i=1,j=0;i<complex_size;++i) {
        unsigned bit=complex_size>>1;
        for(;j&bit;bit>>=1) j^=bit;
        j^=bit;
        if(i<j) { std::swap(re_[i],re_[j]); std::swap(im_[i],im_[j]); }
    }
    for(int len=2;len<=complex_size;len*=2) {
        const int half=len/2,step=CS_N_FFT/len;
        for(int start=0;start<complex_size;start+=len) for(int j=0;j<half;++j) {
            const int a=start+j,b=a+half,k=j*step;
            const float r=tw_re_[k]*re_[b]-tw_im_[k]*im_[b];
            const float q=tw_re_[k]*im_[b]+tw_im_[k]*re_[b];
            re_[b]=re_[a]-r; im_[b]=im_[a]-q; re_[a]+=r; im_[a]+=q;
        }
    }
    // Recombine even/odd spectra without overwriting the FFT256 output.
    const float dc=re_[0]+im_[0],nyquist=re_[0]-im_[0];
    power_[0]=dc*dc/CS_N_FFT;
    power_[complex_size]=nyquist*nyquist/CS_N_FFT;
    for(int k=1;k<complex_size;++k) {
        const int j=complex_size-k;
        const float ar=re_[k],ai=im_[k],br=re_[j],bi=-im_[j];
        const float dr=ar-br,di=ai-bi;
        const float xr=0.5f*(ar+br+tw_re_[k]*di+tw_im_[k]*dr);
        const float xi=0.5f*(ai+bi-tw_re_[k]*dr+tw_im_[k]*di);
        power_[k]=(xr*xr+xi*xi)/CS_N_FFT;
    }
    for(int m=0;m<CS_N_MELS;++m) {
        float sum=0;
        for(int j=0;j<cs_mel_len[m];++j)
            sum+=power_[cs_mel_start[m]+j]*cs_mel_weights[cs_mel_offset[m]+j];
        mel_[index][m]=sum;
    }
}
inline void AudioFeatures::quantize(int8_t *out,float scale,int zero_point) {
    for(int f=0;f<CS_N_FRAMES;++f) for(int m=0;m<CS_N_MELS;++m) {
        const float power=std::max(mel_[f][m]-CS_SUBTRACT_ALPHA*noise_[m],
                                   CS_SUBTRACT_FLOOR*mel_[f][m]);
        const float v=std::log(power+CS_LOG_EPS)/scale+zero_point;
        // Python np.round uses ties-to-even. nearbyint follows default FE_TONEAREST.
        const int q=int(std::nearbyint(v));
        *out++=int8_t(std::max(-128,std::min(127,q)));
    }
}
inline void AudioFeatures::update_noise(float p) {
    if(p<CS_NOISE_UPDATE_BELOW) for(int m=0;m<CS_N_MELS;++m)
        noise_[m]=(1-CS_NOISE_EMA)*noise_[m]+CS_NOISE_EMA*mean_[m];
}
inline float AudioFeatures::rms_dbfs() const {
    // C6 has no hardware floating point: avoid 16000 double operations per log line.
    float sum=0;
    for(float x:audio_) sum+=x*x;
    return 20.0f*std::log10(std::max(std::sqrt(sum/CS_WINDOW_SAMPLES),1e-12f));
}
inline bool AudioFeatures::finite() const {
    for(const auto &row:mel_) for(float v:row) if(!std::isfinite(v)) return false;
    return true;
}
