#pragma once
#include <algorithm>
#include <cstdint>
#include "adc_fir.h"

class Decimator {
public:
    static constexpr int N=ADC_FIR_TAPS, HALF=N/2;
    void reset() { pos_=phase_=0; initialized_=false; }
    bool push(uint16_t raw,int16_t &pcm,bool &clipped) {
        const int16_t x=int(raw)-2048;
        if(!initialized_) { std::fill(history_,history_+N,x); initialized_=true; }
        history_[pos_]=x;
        pos_=(pos_+1)%N;
        if(++phase_<2) return false;
        phase_=0;
        int32_t sum=0;
        // Symmetric half-band FIR: only the non-zero taps (odd k) are multiplied.
        for(int k=1;k<HALF;k+=2) {
            const int a=(pos_+k)%N,b=(pos_+N-1-k)%N;
            sum+=int32_t(ADC_FIR[k])*(int(history_[a])+int(history_[b]));
        }
        sum+=int32_t(ADC_FIR[HALF])*history_[(pos_+HALF)%N];
        const int32_t v=sum/2048; // Q15 -> signed PCM16: multiply normalized ADC by 16.
        clipped=v<-32768 || v>32767;
        pcm=int16_t(std::max(-32768,std::min(32767,int(v))));
        return true;
    }
private:
    int16_t history_[N]{};
    int pos_=0,phase_=0;
    bool initialized_=false;
};
