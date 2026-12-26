// Faust architecture for the upstream examples: the impulse protocol of impulsearch.cpp
// without its MIDI messages, which overwrite every MIDI-mapped control, and without its polyphonic runs.
#ifndef FAUSTFLOAT
#define FAUSTFLOAT double
#endif

#include "controlTools.h"

<< includeIntrinsic >>

    << includeclass >>

    // Print nbsamples frames: an impulse and pressed buttons in the first block, then silence and released buttons.
    // A frame with a NaN or an infinity ends the section and is not printed.
    static void run(int &linenum, int nbsamples, bool random) {
    dsp *DSP = new mydsp();
    FUI ui;
    DSP->buildUserInterface(&ui);
    DSP->buildUserInterface(sound_ui);
    DSP->init(44100);

    const int nins = DSP->getNumInputs(), nouts = DSP->getNumOutputs();
    channels ichan(kFrames, nins), ochan(kFrames, nouts);
    std::vector<FAUSTFLOAT> row(nouts);
    for (int block = 0; nbsamples > 0; block++) {
        if (block == 0) {
            ichan.impulse();
        } else {
            ichan.zero();
        }
        ui.setButtons(block == 0);
        const int nFrames = min(kFrames, nbsamples);
        if (random) {
            const int n1 = rand() % nFrames;
            DSP->compute(n1, ichan.buffers(), ochan.buffers());
            DSP->compute(nFrames - n1, ichan.buffers(n1), ochan.buffers(n1));
        } else {
            DSP->compute(nFrames, ichan.buffers(), ochan.buffers());
        }
        for (int i = 0; i < nFrames; i++) {
            try {
                for (int c = 0; c < nouts; c++) row[c] = normalize(ochan.buffers()[c][i]);
            } catch (...) {
                delete DSP;
                return;
            }
            printf("%6d : ", linenum++);
            for (int c = 0; c < nouts; c++) printf(" %8.6f", row[c]);
            printf("\n");
        }
        nbsamples -= nFrames;
    }
    delete DSP;
}

int main() {
    const int nbsamples = 30000;
    dsp *DSP = new mydsp();
    printHeader(DSP, nbsamples);
    delete DSP;

    int linenum = 0;
    run(linenum, nbsamples / 2, false);
    run(linenum, nbsamples / 2, true);
    return 0;
}
