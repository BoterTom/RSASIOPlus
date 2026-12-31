#include "RateBridge.h"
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
    printf("%u -> %u (%u taps), ripple %.7f dB through %u Hz, phase residual %.8g",
        src,dst,fir.Taps(),ripple,edge,phaseError);
    if (reject <= src/2) printf(", stop amplitude %.8g",peak);
    printf("\n");
    CHECK(ripple<rippleLimit && peak<aliasLimit && phaseError<.0002);
}

// Measure the actual converted tone. The sweep above tests one fractional
// phase at a time, so it cannot see spectral images above the input Nyquist.
static void checkOutput(unsigned src, unsigned dst, unsigned hz, bool reject = false)
{
    RateBridge stereo(src,dst,128), mono(src,dst,128,true);
    const double omega = 6.283185307179586*hz/src;
    const unsigned period = dst/std::gcd(src,dst);
    const unsigned count = period * ((480+period-1)/period);
    const unsigned warm = count;
    double sumRe=0, sumIm=0, energy=0;
    unsigned input=0, output=0;
    float x[256], y[256], monoInput[128], single[128];
    while (output < warm + count) {
        const unsigned n = (std::min)(61u,warm+count-output);
        const unsigned add = stereo.Needed(n)-stereo.Available();
        CHECK(add <= 128);
        for (unsigned i=0; i<add; ++i,++input) {
            monoInput[i] = x[2*i] = float(std::cos(omega*input));
            x[2*i+1] = float(std::sin(omega*input));
        }
        CHECK(stereo.Append(x,add) && mono.Append(monoInput,add));
        uint32_t used=0;
        CHECK(stereo.Produce(y,n,used)==n && mono.Produce(single,n,used)==n);
        for (unsigned i=0; i<n; ++i,++output) {
            const double re=y[2*i], im=y[2*i+1];
            CHECK(std::abs(re-single[i])<1.e-6);
            if (output<warm) continue;
            const double phase=omega*(double(output)*src/dst-stereo.Delay());
            sumRe+=re*std::cos(phase)+im*std::sin(phase);
            sumIm+=im*std::cos(phase)-re*std::sin(phase);
            energy+=re*re+im*im;
        }
    }
    const double gain=std::hypot(sumRe,sumIm)/count;
    // Orthogonal residual over complete phase cycles includes every image,
    // even when its frequency folds back into the destination passband.
    const double residual=std::sqrt((std::max)(0.,energy/count-gain*gain));
    printf("Output %u -> %u at %u Hz, gain %.8g, image RMS %.8g\n",src,dst,hz,gain,residual);
    if (reject) CHECK(std::sqrt(energy/count)<.0001);
    else CHECK(std::abs(20*std::log10(gain))<.001 && residual<.0001);
}

static void fixedHalfband()
{
    PolyphaseResampler fir;
    fir.Initialize(2.,true,1,48000);
    CHECK(fir.Taps()==121 && fir.Delay()==60);
    float x[242];
    double pass=0, edge=0, stop=0;
    for (unsigned hz=0;hz<=48000;hz+=10) {
        if (hz>22000 && hz<26000) continue;
        for (unsigned i=0;i<fir.Taps();++i) {
            const double w=6.283185307179586*hz*(double(i)-60)/96000;
            x[2*i]=float(std::cos(w));
            x[2*i+1]=float(std::sin(w));
        }
        float re,im;
        fir.ProcessFixed(x,0,false,re,im);
        CHECK(std::isfinite(re) && std::abs(im)<1.e-6);
        const auto err=std::abs(1.-re);
        if (hz<=21000) pass=(std::max)(pass,err);
        else if (hz<=22000) edge=(std::max)(edge,err);
        else if (hz>=28000) stop=(std::max)(stop,std::abs(double(re)));
        else CHECK(std::abs(re)<.00088);
    }
    CHECK(pass<9.e-6 && edge<.00088 && stop<9.e-6);
    printf("Fixed 96 -> 48 kHz: 60-frame delay, max deviation through 21 kHz %.8g, from 28 kHz %.8g\n",pass,stop);
}

int main()
{
    fixedHalfband();
    sweep(48000,48000,22000,24001,.001,.001);
    sweep(48000,44100,20000,22050,.01,.0001);
    sweep(44100,48000,20000,22051,.001,.001);
    for (auto rate:{96000u,192000u,384000u}) sweep(rate,48000,20000,28000,.01,.0001);
    for (auto hz:{997u,16000u,20000u}) {
        checkOutput(44100,48000,hz);
        checkOutput(48000,96000,hz);
        checkOutput(96000,48000,hz);
    }
    checkOutput(48000,44100,22500,true);
    checkOutput(96000,48000,30000,true);
}
