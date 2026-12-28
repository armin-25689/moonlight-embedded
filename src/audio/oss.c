/*
 * This file is part of Moonlight Embedded.
 *
 * Copyright (C) 2015-2017 Iwan Timmer
 *
 * Moonlight is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Moonlight is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Moonlight; if not, see <http://www.gnu.org/licenses/>.
 */

#include <sys/soundcard.h>
#include <sys/ioctl.h>
#include "audio.h"

#include <opus_multistream.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define LEGACYUNITSIZE sizeof(short)
#define BETTERUNITSIZE sizeof(float)

static OpusMSDecoder* decoder = NULL;
static void* pcmBuffer = NULL;
static int fd = -1;
static int oss_opened = 0;
static int channelCount;
static int samplesPerFrame;
static int sampleRate;
static int fragment;
static int timesPerSecond;
static unsigned char sampleUnitSize;

static int open_oss(int channelcount, int samplerate, int frag, bool *invalidArgs) {
  static bool need_cook = false;
  const char* oss_name = "/dev/dsp";
  int fd = open(oss_name, O_WRONLY | O_NONBLOCK);
  if (fd == -1) {
    fprintf(stderr, "Open audio device /dev/dsp failed! error %d\n", errno);
    return -1;
  }
  oss_opened = 1;

  int tmp = need_cook ? 1 : 0;
  ioctl(fd, SNDCTL_DSP_COOKEDMODE, &tmp);

  if (frag > 0) {
    tmp = frag;
    // check fragment info when opened oss
    ioctl(fd, SNDCTL_DSP_SETFRAGMENT, &tmp);
  }

  int format;
  int channels = channelcount;
  int rate = samplerate;
  #ifdef AFMT_F32_LE
  format = AFMT_F32_LE;
  sampleUnitSize = BETTERUNITSIZE;
  tmp = format;
  if (ioctl(fd, SNDCTL_DSP_SETFMT, &tmp) == -1 || tmp != format)
  #endif
  {
    format = AFMT_S16_LE;
    sampleUnitSize = LEGACYUNITSIZE;
    tmp = format;
  }
  if (format == AFMT_S16_LE && ioctl(fd, SNDCTL_DSP_SETFMT, &tmp) == -1)
    perror("Set format for /dev/dsp failed.");
  if (ioctl(fd, SNDCTL_DSP_CHANNELS, &channels) == -1)
    perror("Set channels for /dev/dsp failed.");
  if (ioctl(fd, SNDCTL_DSP_SPEED, &rate) == -1)
    perror("Set sample rate for /dev/dsp failed.");
  if (tmp != format || channelcount != channels || rate != samplerate) {
    *invalidArgs = true;
    need_cook = true;
  }

  if (frag > 0) {
    audio_buf_info ninfo;
    ioctl(fd, SNDCTL_DSP_GETOSPACE, &ninfo);
    int wantedSize = frag & 0x0000ffff;
    if (wantedSize < 32 && ninfo.fragsize != (1 << wantedSize))
      *invalidArgs = true;
  }

  return fd;
}

static int reopen_oss(int channelcount, int samplerate, int fragment) {
  if (fd >= 0)
    close(fd);
  // setfragment only allow onece, thus using default.
  bool invalidArgs = false;
  fd = open_oss(channelcount, samplerate, fragment, &invalidArgs);
  if (invalidArgs || fd < 0) {
    oss_opened = 0;
    fprintf(stderr, "Reopen oss autio device failed.\n");
  }
  return fd;
}

static int oss_renderer_init(int audioConfiguration, POPUS_MULTISTREAM_CONFIGURATION opusConfig, void* context, int arFlags) {
  sampleRate = opusConfig->sampleRate;
  samplesPerFrame = opusConfig->samplesPerFrame;
  channelCount = opusConfig->channelCount;
  timesPerSecond = sampleRate / samplesPerFrame;
  int multi = sampleRate < 48000 ? 0 : (sampleRate / 48000 - 1);
  int frag_num = ((sampleRate == 48000 && samplesPerFrame > 240) || multi > 2) ? 9 : 3;
  // buffer size for fragment ,selector 12 is 4096;11 is 2048;10 is 1024; 13is 8192
  int frag_size = (channelCount > 2 ? 14 : 12) + (multi > 2 ? 2 : multi);
  fragment = (frag_num << 16) | frag_size;

  bool invalidArgs = false;
  fd = open_oss(channelCount, sampleRate, fragment, &invalidArgs);
  if (fd < 0)
    return -1;

  if (invalidArgs) {
    fragment = (0x7fff << 16) | frag_size;
    if (reopen_oss(channelCount, sampleRate, fragment) < 0)
      return -1;
  }

  pcmBuffer = malloc(sampleUnitSize * channelCount * samplesPerFrame);
  if (pcmBuffer == NULL)
    return -1;

  int rc;
  decoder = opus_multistream_decoder_create(opusConfig->sampleRate, opusConfig->channelCount, opusConfig->streams, opusConfig->coupledStreams, opusConfig->mapping, &rc);
  if (decoder == NULL) {
    fprintf(stderr, "Create opus decoder failed!\n");
    oss_opened = 0;
  }

  return 0;
}

static void oss_renderer_cleanup() {
  if (decoder != NULL) {
    opus_multistream_decoder_destroy(decoder);
    decoder = NULL;
  }

  if (pcmBuffer != NULL) {
    free(pcmBuffer);
    pcmBuffer = NULL;
  }

  if (fd >= 0) {
    close(fd);
    fd = -1;
  }
}

static void oss_renderer_decode_and_play_sample(char* data, int length) {
  static int times = 0;
  static int errorTimes = 0;
  static int eagainTimes = 0;

  if (oss_opened == 0) return;

  int decodeLen;
  if (sampleUnitSize == BETTERUNITSIZE)
    decodeLen = opus_multistream_decode_float(decoder, data, length, (float *)pcmBuffer, samplesPerFrame, 0);
  else
    decodeLen = opus_multistream_decode(decoder, data, length, (short *)pcmBuffer, samplesPerFrame, 0);

  if (decodeLen > 0) {
    times++;
    if (times > (timesPerSecond << 2)) {
      if (errorTimes > 5)
        eagainTimes++;
      else
        eagainTimes = 0;
      times = 0;
      errorTimes = 0;
    }
    size_t buf_size = decodeLen * channelCount * sampleUnitSize;
    if (write(fd, pcmBuffer, buf_size) != buf_size) {
      errorTimes++;
      if (errorTimes >= (timesPerSecond << 2)) {
        perror("Audio error occurs and close audio play: ");
        oss_opened = 0;
      }
      else if (eagainTimes > 1) {
        eagainTimes = 0;
        if ((fragment >> 16) != 0x7fff) {
          // use default fragment to reopen oss
          fragment = (0x7fff << 16) | (fragment & 0x0000ffff);
          reopen_oss(channelCount, sampleRate, fragment);
        }
      }
    }
  } else if (decodeLen < 0) {
    fprintf(stderr, "Opus error from decode: %d\n", decodeLen);
  }
}

AUDIO_RENDERER_CALLBACKS audio_callbacks_oss = {
  .init = oss_renderer_init,
  .cleanup = oss_renderer_cleanup,
  .decodeAndPlaySample = oss_renderer_decode_and_play_sample,
  .capabilities = CAPABILITY_DIRECT_SUBMIT | CAPABILITY_SUPPORTS_ARBITRARY_AUDIO_DURATION,
};
