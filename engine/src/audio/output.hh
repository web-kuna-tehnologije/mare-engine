#ifndef MARE_AUDIO_OUTPUT_HH
#define MARE_AUDIO_OUTPUT_HH
namespace mare::audio {
bool output_open(int &sample_rate);
void output_close();
int output_available();
int output_push(const float *stereo, int frames);
}
#endif
