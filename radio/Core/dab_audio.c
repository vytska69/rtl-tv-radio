/*
 * dab_audio - DAB+ HE-AAC v2 (960 transform) and DAB Layer II decoding. See dab_audio.h.
 * GPL-3.0-or-later
 */
#include "dab_audio.h"
#include <stdlib.h>
#include <string.h>

/* AAC: AudioToolbox refuses the 960-sample transform (frameLengthFlag = 1 in the
   AudioSpecificConfig makes the decoder answer kAudioCodecUnsupportedFormatError '!dat'), so DAB+
   needs a decoder that has it: FAAD2 (GPL-2.0-or-later, "Code from FAAD2 is copyright (c) Nero AG,
   www.nero.com"), built with ALLOW_SMALL_FRAMELENGTH (its default). Define DAB_AAC_FAAD2 and link
   libfaad. Layer II keeps using the system decoder on Apple platforms. */
#ifdef DAB_AAC_FAAD2
#include <neaacdec.h>

typedef struct {
	NeAACDecHandle h;
	int out_rate, chans;
} faad_dec;

static faad_dec *faad_new(int dac_rate48, int sbr, int ps, int stereo, const uint8_t *asc, int asc_len)
{
	(void)ps; (void)stereo; (void)sbr;
	faad_dec *f = calloc(1, sizeof *f);
	if (!f) return NULL;
	f->h = NeAACDecOpen();
	NeAACDecConfigurationPtr cfg = NeAACDecGetCurrentConfiguration(f->h);
	cfg->outputFormat = FAAD_FMT_16BIT;
	cfg->dontUpSampleImplicitSBR = 0;
	cfg->downMatrix = 0;
	NeAACDecSetConfiguration(f->h, cfg);
	unsigned long rate = 0;
	unsigned char ch = 0;
	if (NeAACDecInit2(f->h, (unsigned char *)asc, (unsigned long)asc_len, &rate, &ch) < 0) {
		NeAACDecClose(f->h);
		free(f);
		return NULL;
	}
	f->out_rate = dac_rate48 ? 48000 : 32000;
	f->chans = ch;
	return f;
}

static int faad_decode(faad_dec *f, const uint8_t *data, int len, int16_t *pcm, int max_frames, int *rate)
{
	NeAACDecFrameInfo fi;
	memset(&fi, 0, sizeof fi);
	int16_t *s = NeAACDecDecode(f->h, &fi, (unsigned char *)data, (unsigned long)len);
	if (rate) *rate = fi.samplerate ? (int)fi.samplerate : f->out_rate;
	if (fi.error || !s || fi.channels == 0) return -1;
	int frames = (int)(fi.samples / fi.channels);
	if (frames > max_frames) frames = max_frames;
	for (int i = 0; i < frames; i++) {
		if (fi.channels == 1) pcm[2 * i] = pcm[2 * i + 1] = s[i];
		else { pcm[2 * i] = s[i * fi.channels]; pcm[2 * i + 1] = s[i * fi.channels + 1]; }
	}
	return frames;
}
#endif

/* AudioSpecificConfig for DAB+ (ISO/IEC 14496-3 1.6.2.1, explicit hierarchical SBR/PS signalling):
   AOT 29 (PS) or 5 (SBR), core rate, channels, extension rate, then AOT 2 + GASpecificConfig with
   frameLengthFlag = 1 (960-sample transform). */
static int dabplus_asc(int dac_rate48, int sbr, int ps, int stereo, uint8_t *out);

#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>

struct dab_adec {
#ifdef DAB_AAC_FAAD2
	faad_dec *faad;
#endif
	AudioConverterRef conv;
	int out_rate, in_ch;
	const uint8_t *pkt;
	UInt32 pkt_len;
	int pkt_given;
	AudioStreamPacketDescription desc;
	int16_t tmp[4096 * 2];
};

static OSStatus feed(AudioConverterRef conv, UInt32 *npk, AudioBufferList *bl, AudioStreamPacketDescription **pd, void *user)
{
	(void)conv;
	dab_adec *a = user;
	if (a->pkt_given) { *npk = 0; return 1; }   /* "no more data for now" */
	bl->mNumberBuffers = 1;
	bl->mBuffers[0].mData = (void *)a->pkt;
	bl->mBuffers[0].mDataByteSize = a->pkt_len;
	bl->mBuffers[0].mNumberChannels = (UInt32)a->in_ch;
	a->desc.mStartOffset = 0;
	a->desc.mVariableFramesInPacket = 0;
	a->desc.mDataByteSize = a->pkt_len;
	if (pd) *pd = &a->desc;
	*npk = 1;
	a->pkt_given = 1;
	return noErr;
}

static dab_adec *make(AudioStreamBasicDescription *in, const uint8_t *cookie, int cookie_len, int out_rate)
{
	dab_adec *a = calloc(1, sizeof *a);
	if (!a) return NULL;
	AudioStreamBasicDescription out = {0};
	out.mSampleRate = out_rate;
	out.mFormatID = kAudioFormatLinearPCM;
	out.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
	out.mChannelsPerFrame = 2;
	out.mBitsPerChannel = 16;
	out.mBytesPerFrame = 4;
	out.mFramesPerPacket = 1;
	out.mBytesPerPacket = 4;
	if (AudioConverterNew(in, &out, &a->conv) != noErr) { free(a); return NULL; }
	if (cookie && cookie_len > 0 &&
	    AudioConverterSetProperty(a->conv, kAudioConverterDecompressionMagicCookie, (UInt32)cookie_len, cookie) != noErr) {
		AudioConverterDispose(a->conv);
		free(a);
		return NULL;
	}
	a->out_rate = out_rate;
	a->in_ch = (int)in->mChannelsPerFrame;
	return a;
}

dab_adec *dab_adec_new_aac(int dac_rate48, int sbr, int ps, int stereo)
{
	uint8_t asc[8];
	int asc_len = dabplus_asc(dac_rate48, sbr, ps, stereo, asc);
#ifdef DAB_AAC_FAAD2
	dab_adec *a = calloc(1, sizeof *a);
	if (!a) return NULL;
	a->faad = faad_new(dac_rate48, sbr, ps, stereo, asc, asc_len);
	if (!a->faad) { free(a); return NULL; }
	a->out_rate = dac_rate48 ? 48000 : 32000;
	return a;
#else
	/* AudioToolbox: rejects frameLengthFlag = 1 on current macOS, kept for completeness */
	int out_rate = dac_rate48 ? 48000 : 32000;
	AudioStreamBasicDescription in = {0};
	in.mSampleRate = sbr ? out_rate / 2 : out_rate;
	in.mFormatID = kAudioFormatMPEG4AAC;
	in.mChannelsPerFrame = (ps || stereo) ? 2 : 1;
	in.mFramesPerPacket = 1024;
	uint8_t ck[64];
	int n = 0;
	int dsi = 2 + asc_len, dcd = 2 + 13 + dsi, esd = 3 + dcd + 3;
	ck[n++] = 0x03; ck[n++] = (uint8_t)esd; ck[n++] = 0; ck[n++] = 0; ck[n++] = 0;
	ck[n++] = 0x04; ck[n++] = (uint8_t)(13 + dsi);
	ck[n++] = 0x40; ck[n++] = 0x15;
	for (int i = 0; i < 11; i++) ck[n++] = 0;
	ck[n++] = 0x05; ck[n++] = (uint8_t)asc_len;
	memcpy(ck + n, asc, (size_t)asc_len); n += asc_len;
	ck[n++] = 0x06; ck[n++] = 1; ck[n++] = 0x02;
	dab_adec *a = make(&in, NULL, 0, out_rate);
	if (a && AudioConverterSetProperty(a->conv, kAudioConverterDecompressionMagicCookie, (UInt32)n, ck) != noErr) {
		dab_adec_free(a);
		a = NULL;
	}
	return a;
#endif
}

dab_adec *dab_adec_new_mp2(int sample_rate, int channels)
{
	AudioStreamBasicDescription in = {0};
	in.mSampleRate = sample_rate;
	in.mFormatID = kAudioFormatMPEGLayer2;
	in.mChannelsPerFrame = (UInt32)channels;
	in.mFramesPerPacket = 1152;
	return make(&in, NULL, 0, sample_rate);
}

int dab_adec_decode(dab_adec *a, const uint8_t *data, int len, int16_t *pcm, int max_frames, int *rate)
{
	if (!a || len <= 0) return -1;
#ifdef DAB_AAC_FAAD2
	if (a->faad) return faad_decode(a->faad, data, len, pcm, max_frames, rate);
#endif
	a->pkt = data;
	a->pkt_len = (UInt32)len;
	a->pkt_given = 0;
	int total = 0;
	for (int round = 0; round < 4 && total < max_frames; round++) {
		UInt32 frames = (UInt32)(max_frames - total);
		if (frames > 4096) frames = 4096;
		AudioBufferList bl;
		bl.mNumberBuffers = 1;
		bl.mBuffers[0].mNumberChannels = 2;
		bl.mBuffers[0].mDataByteSize = frames * 4;
		bl.mBuffers[0].mData = pcm + total * 2;
		OSStatus st = AudioConverterFillComplexBuffer(a->conv, feed, a, &frames, &bl, NULL);
		total += (int)frames;
		if (st != noErr || frames == 0) {
			if (st != noErr && st != 1 && total == 0) { if (rate) *rate = a->out_rate; return -1; }
			break;
		}
	}
	if (rate) *rate = a->out_rate;
	return total;
}

void dab_adec_free(dab_adec *a)
{
	if (!a) return;
#ifdef DAB_AAC_FAAD2
	if (a->faad) { NeAACDecClose(a->faad->h); free(a->faad); }
#endif
	if (a->conv) AudioConverterDispose(a->conv);
	free(a);
}

#else   /* no system codec: AAC through FAAD2 when built with it, no Layer II */

struct dab_adec {
#ifdef DAB_AAC_FAAD2
	faad_dec *faad;
#endif
	int dummy;
};
dab_adec *dab_adec_new_aac(int dac_rate48, int sbr, int ps, int stereo)
{
#ifdef DAB_AAC_FAAD2
	uint8_t asc[8];
	int asc_len = dabplus_asc(dac_rate48, sbr, ps, stereo, asc);
	dab_adec *a = calloc(1, sizeof *a);
	if (!a) return NULL;
	a->faad = faad_new(dac_rate48, sbr, ps, stereo, asc, asc_len);
	if (!a->faad) { free(a); return NULL; }
	return a;
#else
	(void)dac_rate48; (void)sbr; (void)ps; (void)stereo;
	return NULL;
#endif
}
dab_adec *dab_adec_new_mp2(int sample_rate, int channels) { (void)sample_rate; (void)channels; return NULL; }
int dab_adec_decode(dab_adec *a, const uint8_t *data, int len, int16_t *pcm, int max_frames, int *rate)
{
#ifdef DAB_AAC_FAAD2
	if (a && a->faad) return faad_decode(a->faad, data, len, pcm, max_frames, rate);
#endif
	(void)a; (void)data; (void)len; (void)pcm; (void)max_frames; (void)rate;
	return -1;
}
void dab_adec_free(dab_adec *a)
{
	if (!a) return;
#ifdef DAB_AAC_FAAD2
	if (a->faad) { NeAACDecClose(a->faad->h); free(a->faad); }
#endif
	free(a);
}

#endif

typedef struct { uint8_t *b; int n; } bw;
static void put(bw *w, unsigned v, int bits)
{
	for (int i = bits - 1; i >= 0; i--) {
		if ((v >> i) & 1) w->b[w->n >> 3] |= (uint8_t)(0x80 >> (w->n & 7));
		w->n++;
	}
}

static int dabplus_asc(int dac_rate48, int sbr, int ps, int stereo, uint8_t *out)
{
	int out_rate = dac_rate48 ? 48000 : 32000;
	int core = sbr ? out_rate / 2 : out_rate;
	int core_idx = core == 48000 ? 3 : core == 32000 ? 5 : core == 24000 ? 6 : 8;   /* 16000 -> 8 */
	int out_idx = out_rate == 48000 ? 3 : 5;
	memset(out, 0, 8);
	bw w = { out, 0 };
	if (sbr) {
		put(&w, ps ? 29 : 5, 5);
		put(&w, (unsigned)core_idx, 4);
		put(&w, stereo ? 2 : 1, 4);
		put(&w, (unsigned)out_idx, 4);
		put(&w, 2, 5);
	} else {
		put(&w, 2, 5);
		put(&w, (unsigned)core_idx, 4);
		put(&w, stereo ? 2 : 1, 4);
	}
	put(&w, 1, 1);   /* frameLengthFlag: 960 */
	put(&w, 0, 1);   /* dependsOnCoreCoder */
	put(&w, 0, 1);   /* extensionFlag */
	return (w.n + 7) / 8;
}
