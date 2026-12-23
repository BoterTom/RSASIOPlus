#include "PolyphaseResampler.h"
#include "Check.h"
#include <cmath>
#include <cstdio>

static void sweep(unsigned src,unsigned dst,unsigned edge,unsigned reject,double rippleLimit,double aliasLimit)
{
    PolyphaseResampler fir;
    fir.Initialize(double(src)/dst,true,0,dst);
    double ripple=0,peak=0,phaseError=0;
    float x[PolyphaseResampler::MaxTaps*2];
    for (unsigned hz=0;hz<=src/2;hz+=50) {
        if (hz>edge && hz<reject) continue;
        const double w=6.283185307179586*hz/src;
        for (unsigned i=0;i<fir.Taps();++i) {
            const double t=w*(double(i)-fir.Delay());
            x[2*i]=float(std::cos(t)); x[2*i+1]=float(std::sin(t));
        }
        for (int j=0;j<=512;++j) {
            const double shift=j/512.;
            float l,r;
            fir.Process(x,shift,l,r);
            const double gain=std::hypot(double(l),double(r));
            CHECK(std::isfinite(gain));
            if (hz<=edge) {
                ripple=std::max(ripple,std::abs(20*std::log10(gain)));
                phaseError=std::max(phaseError,std::abs(l*std::sin(w*shift)-r*std::cos(w*shift)));
            } else peak=std::max(peak,gain);
        }
    }
    printf("%u -> %u (%u taps), ripple %.7f dB through %u Hz, phase residual %.8g, stop amplitude %.8g\n",
        src,dst,fir.Taps(),ripple,edge,phaseError,peak);
    CHECK(ripple<rippleLimit && peak<aliasLimit && phaseError<.0002);
}
int main()
{
    sweep(48000,48000,22000,24001,.001,.001);
    sweep(48000,44100,20000,22050,.01,.0001);
    sweep(44100,48000,20000,22051,.001,.001);
    for (auto rate:{96000u,192000u,384000u}) sweep(rate,48000,20000,28000,.01,.0001);
}
